/**
 * @file qb/io/async/io.h
 * @brief Core asynchronous I/O class templates for event-driven operations.
 *
 * This file defines the fundamental class templates for asynchronous I/O operations
 * in the QB IO library. It includes base classes for handling events, timeouts,
 * file watching, and bidirectional I/O with protocol-based message processing.
 *
 * The classes in this file use the Curiously Recurring Template Pattern (CRTP)
 * to provide static polymorphism, avoiding the overhead of virtual function calls
 * while still allowing customization in derived classes.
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
 * @ingroup IO
 */

#ifndef QB_IO_ASYNC_IO_H
#define QB_IO_ASYNC_IO_H

#include <cassert>
#include <cerrno>
#include <exception>
#include <filesystem>
#include <memory>
#include <new>
#include <type_traits>
#include <vector>
#if defined(__APPLE__) && __has_include(<__cxxabi_config.h>)
#include <cxxabi.h> /* abi::__cxa_uncaught_exceptions(): detail::exceptions_in_flight() */
#endif
#include <qb/system/time.h>
#include <qb/utility/part.h>
#include <qb/utility/abi.h> /* QB_ABI_ANCHOR */
#include <qb/utility/type_traits.h>
#include "../config.h"
#include "../stream.h"
#include "../system/path_octets.h"
#include "../system/sys__socket.h"
#include "destructible.h"
#include "event/all.h"
#include "listener.h"
#include "protocol.h"
#include "teardown.h"

// Modern C++: member check macros replaced by traits in qb/utility/type_traits.h
// - qb::has_type_Protocol<T>
// - qb::has_flush<C, Args...> / qb::has_flush_r<C, Ret, Args...>

#define Derived static_cast<_Derived &>(*this)

// Whether the member that a call without arguments finds in the class is the one its component gives it, whatever other
// overloads the class adds. A name of one function tells by its type. An overload set has none: the function of it that takes
// no argument is compared with the component's. `std::bool_constant`: no pointer to a virtual function is compared in a
// constant expression, and a class that declares one has a member of its own. (g++ 13, and 14 on arm64, fold none without its noexcept.)
#define QB_IS_THE_COMPONENTS(name, qualifiers)                                                                                            \
    requires(T &object) {                                                                                                                 \
        requires std::bool_constant<(static_cast<decltype(object.name()) (T::*)() qualifiers>(&T::name)                                   \
                                     == static_cast<decltype(object.name()) (T::*)() qualifiers>(&detail::component_t<T>::name))>::value; \
    }
#define QB_GIVEN_BY_THE_COMPONENT(name)                                                                      \
    {                                                                                                        \
        if constexpr (requires { requires detail::given_by<decltype(&T::name), detail::component_t<T>>; })   \
            return true;                                                                                     \
        else if constexpr (requires(T &object) { static_cast<decltype(object.name()) (T::*)()>(&T::name); }) \
            return QB_IS_THE_COMPONENTS(name, ) || QB_IS_THE_COMPONENTS(name, noexcept);                     \
        else                                                                                                 \
            return QB_IS_THE_COMPONENTS(name, const) || QB_IS_THE_COMPONENTS(name, const noexcept);          \
    }

// What `detail::class_operations` asks of the class on an io base, asked by that base: with its access, which a class may
// give to it alone. The uses are those 3.3.0 made of each member. For the two bases that a component of qb's is built on.
#define QB_ASKS_THE_CLASS                                                                                                                \
    friend struct detail::class_operations;                                                                                              \
    template <detail::operation Asked, typename T>                                                                                       \
    [[nodiscard]] static constexpr bool qb_class_answers() noexcept {                                                                    \
        using enum detail::operation;                                                                                                    \
        if constexpr (Asked == shared)                                                                                                   \
            return requires(T &object, std::shared_ptr<void> &held) { held = object.shared(); };                                         \
        else if constexpr (Asked == write)                                                                                               \
            return requires(T &object, std::remove_cvref_t<decltype(object.write())> &answer) {                                          \
                static_cast<bool>(answer < 0);                                                                                           \
                static_cast<std::size_t>(answer);                                                                                        \
            };                                                                                                                           \
        else if constexpr (Asked == pending_write)                                                                                       \
            return requires(T &object) { static_cast<std::size_t>(object.pendingWrite()); };                                             \
        else if constexpr (Asked == out)                                                                                                 \
            return requires(T &object, char const octet) { object.out() << octet; };                                                     \
        else if constexpr (Asked == max_write_buffer_size)                                                                               \
            return requires(T &object) { static_cast<std::size_t>(object.max_write_buffer_size()); };                                    \
        else if constexpr (Asked == read)                                                                                                \
            return requires(T &object) { static_cast<std::size_t>(object.read()); };                                                     \
        else if constexpr (Asked == pending_read)                                                                                        \
            return requires(T &object) { static_cast<std::size_t>(object.pendingRead()); };                                              \
        else if constexpr (Asked == flush)                                                                                               \
            return requires(T &object) { object.flush(std::size_t{}); };                                                                 \
        else if constexpr (Asked == eof)                                                                                                 \
            return requires(T &object) { object.eof(); };                                                                                \
        else if constexpr (Asked == reset_input)                                                                                         \
            return requires(T &object) { object.in().reset(); };                                                                         \
        else if constexpr (Asked == close)                                                                                               \
            return requires(T &object) { object.close(); };                                                                              \
        else                                                                                                                             \
            return requires { typename std::bool_constant<static_cast<bool>(T::do_read)>; };                                             \
    }                                                                                                                                    \
    template <detail::operation Asked, typename T>                                                                                       \
    [[nodiscard]] static constexpr bool qb_component_answers() noexcept {                                                                \
        using enum detail::operation;                                                                                                    \
        if constexpr (Asked == shared)                                                                                                   \
            QB_GIVEN_BY_THE_COMPONENT(shared)                                                                                            \
        else if constexpr (Asked == write)                                                                                               \
            QB_GIVEN_BY_THE_COMPONENT(write)                                                                                             \
        else if constexpr (Asked == pending_write)                                                                                       \
            QB_GIVEN_BY_THE_COMPONENT(pendingWrite)                                                                                      \
        else if constexpr (Asked == out)                                                                                                 \
            QB_GIVEN_BY_THE_COMPONENT(out)                                                                                               \
        else if constexpr (Asked == read)                                                                                                \
            QB_GIVEN_BY_THE_COMPONENT(read)                                                                                              \
        else {                                                                                                                           \
            static_assert(Asked == pending_read);                                                                                        \
            QB_GIVEN_BY_THE_COMPONENT(pendingRead)                                                                                       \
        }                                                                                                                                \
    }                                                                                                                                    \
    template <typename T>                                                                                                                \
    QB_GNU_ALWAYS_INLINE static void qb_reset_input(T &object) noexcept {                                                                \
        detail::asked<detail::operation::reset_input>(object).in().reset();                                                              \
    }                                                                                                                                    \
    template <typename T>                                                                                                                \
    QB_GNU_ALWAYS_INLINE static constexpr void qb_reads_what_it_counts() noexcept {                                                      \
        constexpr bool own_pending_read_has_its_read =                                                                                   \
            detail::class_operations::supplied<detail::operation::pending_read, detail::operation::read, T>();                           \
        static_assert(                                                                                                                   \
            own_pending_read_has_its_read,                                                                                               \
            "qb::io: this class's pendingRead() hides the count of the input that read() brings: rename it, or provide read() with it"); \
    }

namespace qb::io::transport {
class stcp;
class udp;
} // namespace qb::io::transport

namespace qb::io::async {

namespace detail {
/**
 * @brief A transport whose every read is ONE DATAGRAM (`transport::udp` declares `has_reset_on_pending_read`):
 *        what the protocol leaves unconsumed after that datagram is an incomplete frame of THAT sender, never the
 *        beginning of the next datagram's frame (Huly QB-303).
 * @details The component supplies the flag. Stream transports declare it false. Without a component
 *          the class supplies its own transport contract, and an absent flag means stream semantics.
 */
template <typename T>
concept resets_input_per_read = requires { requires component_t<T>::has_reset_on_pending_read; };

/// Whether `Member`, the type of `&T::flush`, is the `flush()` of qb's input stream (`qb::io::istream`), which does nothing
/// for a size of 0.
template <typename Member>
inline constexpr bool flushes_an_input_stream = false;
template <typename Type, typename IO>
inline constexpr bool flushes_an_input_stream<Type qb::io::istream<IO>::*> = true;

/**
 * @brief What `qb_input_holder()` of a component answers when its transport holds input below its descriptor: octets no
 *        readiness of the socket announces, for a next `read()` to take (Huly QB-86).
 * @details qb's TLS transport does (`transport::stcp`), itself or as a base. A transport of the program's own says so by
 *          a constant, `static constexpr bool holds_input = true;`: its `held_input()` counts those octets, and its
 *          `last_read_filled()`, where it has one, says whether its last read can have left some. The two names alone say
 *          nothing: a class written before qb asked them may have either for a purpose of its own (Huly QB-1284).
 */
template <typename Holder>
concept holds_input = !std::is_null_pointer_v<Holder>;

/**
 * @brief An io object that serves every peer through ONE socket: a datagram object (`udp::server`), or an acceptor,
 *        whose message is one connection -- its transport declares `accepts_connections` (`transport::accept`,
 *        `transport::saccept`). One handler that throws must not take the service from every other peer: such an object
 *        is never ended by it (Huly QB-1283). A declared trait, as for a datagram transport: a session that happened to
 *        have a member of an acceptor's name was taken for one.
 */
template <typename T>
concept serves_every_peer = resets_input_per_read<T> || requires { requires component_t<T>::accepts_connections; };

/**
 * @brief What a handler's exception does to an io object of type `T` (Huly QB-1283): an object that serves every peer
 *        goes on; any other ends, as its connection. Read in a member function's body, where `T` is complete.
 */
template <typename T>
inline constexpr after_throw after_throw_of = serves_every_peer<T> ? after_throw::goes_on : after_throw::ends;

/// Makes non-blocking the transport of a component that starts. @return false when the system refuses: a read or a write of
/// it could wait. A `set_nonblocking()` that answers no `int` -- a file's, a program's own -- refuses nothing.
template <typename Transport>
[[nodiscard]] QB_GNU_ALWAYS_INLINE bool
made_nonblocking(Transport &transport) noexcept {
    if constexpr (std::is_same_v<decltype(transport.set_nonblocking(true)), int>)
        return transport.set_nonblocking(true) == 0;
    else {
        static_cast<void>(transport.set_nonblocking(true));
        return true;
    }
}

/// The start of a component whose transport the system keeps blocking (Huly QB-1414): nothing is read or written, and its
/// loop's next dispatch ends the component as a socket error does, with the error of the refusal. The watcher is stopped,
/// both ways in its mask: what asks for a read or a write before that dispatch starts nothing.
QB_NOINLINE QB_COLD inline void
end_refused_start(event::io &watcher, int &system_error) noexcept {
    system_error = qb::io::socket::get_last_errno();
    watcher.stop();
    watcher.set(EV_READ | EV_WRITE);
    detail::feed_own_watcher(watcher, EV_ERROR);
}

/// Cuts the datagram a datagram component's transport was building (Huly QB-1284), as a refused append
/// cuts one; nothing for any other component. Declared here for `drop_datagram_on_handler_exception()`, defined with
/// `output_access` below, which reaches the transport's own member.
template <typename Component>
void cut_datagram_under_construction(Component &component) noexcept;

/// Drops the datagram that its protocol refused, and counts it. Declared here for the same function, defined below too.
template <typename Component>
void drop_refused_datagram(Component &component, IProtocol &protocol) noexcept;

/**
 * @brief A datagram object's message handler threw (Huly QB-1283): the object goes on -- it serves every peer -- and
 *        the rest of THIS datagram, its sender's, is dropped with the protocol's partial state, as `handle_post_read()`
 *        drops an incomplete frame (Huly QB-303). Called from the `catch (...)` that contains the exception. And the
 *        answer the handler was building through the RAW transport (`out() << x`) is cut, as a refused append cuts
 *        its datagram (Huly QB-1284): a publish expression (`*this << a << b`) seals or cuts its own
 *        datagram before the handler goes on (`datagram_builder`), so a raw build is all that can be under
 *        construction here -- this dispatch's own: the read that delivered the datagram sealed what came before it --,
 *        never sent in part; what the handler's expressions completed leaves. Only here: a raw build that another
 *        handler leaves when it throws -- a timer's, `on(event::eos)` -- is sealed by the next seal and leaves.
 */
template <typename Component>
QB_NOINLINE QB_COLD void
drop_datagram_on_handler_exception(Component &component, IProtocol &protocol) noexcept {
    log_handler_exception("on(message)", "the rest of the datagram is dropped, the datagram object goes on");
    if (datagram_refusal::in_on_message(protocol)) {
        detail::drop_refused_datagram(component, protocol); // it refused the message, then threw: one datagram, counted once
    } else {
        class_operations::reset_input(component);
        protocol.reset();
    }
    detail::cut_datagram_under_construction(component);
}

/// Whether `Base<...>` is a base of `T` that ends (`disconnect(int)`).
template <typename T, template <typename...> class Base>
concept ends_through = requires(qb::detail::found_part<T, Base> &base) { base.disconnect(int{}); };

/// Calls `act` with each io base of `object` that ends: the one of a class on one, every one of a class on two.
template <typename T, typename Act>
void
each_ending_base(T &object, Act &&act) {
    if constexpr (ends_through<T, input>)
        act(qb::detail::reach<qb::detail::found_part<T, input>>(object));
    if constexpr (ends_through<T, output>)
        act(qb::detail::reach<qb::detail::found_part<T, output>>(object));
    if constexpr (ends_through<T, io>)
        act(qb::detail::reach<qb::detail::found_part<T, io>>(object));
    if constexpr (ends_through<T, buffered_io>)
        act(qb::detail::reach<qb::detail::found_part<T, buffered_io>>(object));
}

/// A timer of an object on two io bases, of which one at least ends: a file it tails and an `output<>`, an `input<>`
/// and an `output<>`.
template <typename T>
concept timeout_of_two_io_bases =
    on_two_io_bases<T> && (ends_through<T, input> || ends_through<T, output> || ends_through<T, io> || ends_through<T, buffered_io>);

/**
 * @brief An object whose `with_timeout` timer is one of an io object's handlers: an io base of it has a `disconnect(int)`
 *        (`input<>`, `output<>`, `io<>`, `buffered_io<>`). What its `on(event::timer&)` throws is contained there and
 *        does to it what its data path's handlers' does (Huly QB-1283): a connection whose inactivity handler stopped
 *        part-way kept no inactivity bound at all.
 */
template <typename T>
concept timeout_of_io_object =
    timeout_of_two_io_bases<T>
    || (requires { typename found_io_base_t<T>; } && (!std::is_void_v<found_io_base_t<T>> || requires { typename T::base_io_t; })
        && requires(T &object) { qb::detail::reach<session_io_base_t<T>>(object).disconnect(int{}); });

/// The object `watcher` serves has no descriptor any more, and one of its handlers has just returned: whether that is its
/// end, `ends_by_its_own_close()` of each io base. Out of line: nothing of it is on the path of a transport that is open.
/// @return false for an object that is over already, or that was let go with no reason: stop(), a transport handed over.
[[nodiscard]] QB_NOINLINE QB_COLD inline bool
ends_by_its_own_close(event::io const &watcher, unsigned char const disposed, int &reason, int &system_error) noexcept {
    if (disposed || (!reason && !watcher.is_active()))
        return false;
    if (!reason)
        reason = static_cast<int>(event::disconnect_reason::user_initiated);
    system_error = 0;
    return true;
}

/// What a handler that no dispatch of an io base called is followed by -- its object's timer's, one its other base called:
/// each io base whose transport that handler closed ends, by its next dispatch, as after a `disconnect()` made there
/// (Huly QB-1424).
struct closed_by_a_handler {
    template <typename Base>
    static void
    ends(Base &base) noexcept {
        if constexpr (requires { base.lost_its_transport(); }) {
            if (!detail::has_ended(base) && base.lost_its_transport() && base.ends_by_its_own_close()) [[unlikely]]
                base.disconnect(base._reason);
        }
    }
    template <typename T>
    static void
    after(T &object) noexcept {
        if constexpr (timeout_of_two_io_bases<T>)
            detail::each_ending_base(object, [](auto &base) { closed_by_a_handler::ends(base); });
        else
            closed_by_a_handler::ends(qb::detail::reach<session_io_base_t<T>>(object));
    }
};

/// Whether an object its timer's handler threw in goes on: on two io bases, as long as one of them has not ended.
template <typename T>
[[nodiscard]] bool
goes_on_after_its_timer(T &object) noexcept {
    if constexpr (timeout_of_two_io_bases<T>) {
        bool connected = false;
        detail::each_ending_base(object, [&connected](auto &base) { connected = connected || !detail::has_ended(base); });
        return connected;
    } else
        return qb::detail::reach<session_io_base_t<T>>(object).is_connected();
}

/// `end_on_handler_exception()` for the timer of an object on two io bases: one line logged, and each base that had not
/// ended before its handler threw ends with `handler_error`. The other's end stands, whoever made it, and its reason:
/// 0 for the one its peer closed.
template <typename T>
QB_NOINLINE QB_COLD void
end_each_base_on_timer_exception(T &object) noexcept {
    bool ends = false;
    detail::each_ending_base(object, [&ends](auto &base) { ends = ends || !detail::has_ended(base); });
    log_handler_exception("on(event::timer)", ends ? "the object ends (handler_error), on each io base that had not ended"
                                                   : "the object ends: it had ended before its handler threw");
    detail::each_ending_base(object, [](auto &base) {
        if (!detail::has_ended(base))
            base.disconnect(static_cast<int>(event::disconnect_reason::handler_error));
    });
}

/**
 * @brief A component whose transport is a socket: `transport().native_handle()` yields the native socket handle, the
 *        one a lingering close shuts down for sending (Huly QB-1089). Spelled over the type, not `*this`: MSVC 19.51
 *        evaluated the same compound requirement, written on `*this` in the `if constexpr` of the member function
 *        that tests it, as unsatisfied for a session whose transport satisfies it.
 */
template <typename T>
concept has_socket_transport = requires(component_t<T> &component) {
    { component.transport().native_handle() } -> std::same_as<std::remove_cv_t<decltype(qb::io::invalid_socket)>>;
};

/**
 * @brief A component over a TLS socket, whose read can have to WRITE before it reads and whose write can have to wait
 *        for the PEER (Huly QB-1270): a handshake message -- a renegotiation's, a post-handshake one, a server's own
 *        flight -- answers what a read took, and the socket may not take it at once (`tcp::ssl::socket::
 *        read_wants_write()`); OpenSSL must read the peer's next message before a write takes anything
 *        (`write_wants_read()`). The io layer waits for what OpenSSL waits for: writability for that read, which a
 *        peer waiting for the message never ends with readability; readability for that write, where writability --
 *        a connected socket stays writable -- woke the loop on every pass. And a handshake after the first
 *        (`rehandshaking()`), whose interleaved application data OpenSSL takes from a read alone, is driven by the
 *        read. Every other transport compiles none of it (two bools of `io<>` stay, in its padding).
 */
template <typename T>
concept tls_io = requires(component_t<T> &component) { requires qb::detail::on_tls_socket<decltype(component.transport())>; };

/// With nothing queued, `output<>` steps only qb's TLS socket. A derived socket's own names belong to the program.
template <typename T>
concept steps_handshake = tls_io<T>;

/**
 * @brief Where a component's READING stands (`pause_reading()` / `resume_reading()`, Huly QB-1270): one byte, read
 *        with the disconnection reason -- the slicing loop tests both in one branch.
 * @details `read_suspended`: no message is handed to the protocol, and nothing is read for the application.
 *          `read_retained`: the input buffer holds octets no read pass has shown the protocol -- what followed the
 *          message whose handler suspended, what a handshake's read brought meanwhile. Under a suspension it waits for
 *          the resume; alone, reading is resumed and the next dispatch slices that input before anything is read: owed
 *          until then, a `stop()` and a `start()` included. Octets a pass left because their message is incomplete are
 *          not retained: the protocol has seen them, and a resume asks nothing for them.
 */
enum read_state : std::uint8_t { read_flowing = 0, read_suspended = 1, read_retained = 2 };

/// What a dispatch the component refused was for, in the four bits the protocol list keeps (`dispatch_refused()`):
/// readability, writability, anything more -- the event a `disconnect()` feeds --, and the loop's error (fd_kill()),
/// handed back as itself once the ending is over, never as EV_UNDEF.
enum refused_dispatch : std::uint32_t { refused_read = 1u, refused_write = 2u, refused_more = 4u, refused_error = 8u };

[[nodiscard]] constexpr std::uint32_t
refused_for(int const revents) noexcept {
    static_assert(EV_READ == static_cast<int>(refused_read) && EV_WRITE == static_cast<int>(refused_write));
    const auto          bits      = static_cast<std::uint32_t>(revents);
    const std::uint32_t readiness = refused_read | refused_write, more = killed_by_its_loop(revents) ? refused_error : refused_more;
    return (bits & readiness) | ((bits & ~readiness) != 0u ? more : 0u);
}

/// What the read branch of a dispatch does once `suspended_read()` has looked at a component that is not flowing.
enum class suspended_dispatch : std::uint8_t {
    served,   ///< nothing more to read in this dispatch: it counts as served, and the write pass follows
    returned, ///< the dispatch is over (a read that would block)
    failed,   ///< the read failed, or a handler ended the connection: dispose
    closed,   ///< a handler closed the transport, or handed it over (`input<>`: `io<>` slices in its own dispatch)
    resumed   ///< slice retained bytes without reading the socket
};

/// The thread's `listener::current`, for what registers a watcher on it. Once it is built the thread's record holds
/// its address (`thread_loop_t::owner`) and it is taken there, as `thread_listener_loop()` takes its loop: by its
/// name it is a call at every use -- the thread_local has a constructor, and each use asks whether it ran --, and g++
/// builds its address again for each member read. Unborn, the record holds no address and the listener is named,
/// which builds it. Gone, the record still holds the address its name gives, and nothing is read through it here:
/// its `registerEvent()` stops the process by name before it reads a member (`listener::_require_loop()`), as it
/// does when named. One load and one test, no more: with the record's phase asked too, the constructor of a timer
/// passes clang's inlining threshold, and a timer made and destroyed where that constructor was inlined pays its
/// call (counted on the timer cells: the commit has the figures).
[[nodiscard]] inline listener &
thread_listener() {
    if (void const *const owner = thread_loop().owner) [[likely]]
        return *const_cast<listener *>(static_cast<listener const *>(owner));
    return listener::current;
}
} // namespace detail

/**
 * @class base
 * @ingroup Async
 * @brief Base class for all qb-io asynchronous components that interact with the event listener.
 *
 * This template class provides the foundational mechanism for registering and unregistering
 * a specific libev event watcher (represented by `_EV_EVENT`) with the thread-local
 * `qb::io::async::listener::current`. Derived classes (using CRTP via `_Derived`)
 * will typically inherit from this to manage their primary event watcher.
 *
 * @note **Thread Safety:** Instances of classes derived from `base` are designed to be used
 *       exclusively within a single thread (VirtualCore). They must not be shared between threads.
 *       This is enforced by the thread-local nature of `listener::current`. All event handlers
 *       (`on()` methods) are called sequentially within the same thread, eliminating the need
 *       for synchronization primitives. On Windows, libev’s epoll path uses wepoll (IOCP); keep
 *       the whole loop lifecycle on that thread (see `listener` documentation).
 *
 * @tparam _Derived The derived class type (CRTP pattern).
 * @tparam _EV_EVENT The specific `qb::io::async::event::*` type (which wraps a libev watcher, e.g., `event::io`, `event::timer`).
 */
template <typename _Derived, typename _EV_EVENT>
class base {
protected:
    _EV_EVENT &_async_event; /**< Reference to the registered libev-based event watcher. */

    /**
     * @brief Registers the event watcher with the current listener: `_async_event` is what `registerEvent` returns for
     *        `Derived`, kept as this event type's handler -- under construction here, and nothing of it is used.
     */
    QB_NO_SANITIZE_VPTR
    base()
        : _async_event(detail::thread_listener().registerEvent<_EV_EVENT>(Derived)) {}

    /**
     * @brief Destructor that unregisters the event watcher.
     * @details Stops the event watcher and unregisters it from the listener to prevent dangling references
     *          and ensure proper cleanup of libev resources.
     *          Specifically, it calls `_async_event.stop()` and then `listener::release(_async_event._interface)`.
     */
    ~base() {
        // std::cout << "handle=" << _async_event.fd
        //           << " disposed async.stop()" << std::endl;
        _async_event.stop();
        listener::release(_async_event._interface); // frees a wrapper clear() detached without reaching a listener
    }
};

/**
 * @class with_timeout
 * @ingroup Async
 * @brief CRTP base class that adds timeout functionality to derived asynchronous components.
 *
 * This template class extends `qb::io::async::base` by incorporating an `event::timer`.
 * It allows the derived class to set a timeout, after which an `on(event::timer&)` method
 * in the derived class is triggered if no activity (signaled by `updateTimeout()`) is detected.
 *
 * @tparam _Derived The derived class type (CRTP pattern) that will handle the timeout event.
 */
template <typename _Derived>
class with_timeout : public base<with_timeout<_Derived>, event::timer> {
    ev_tstamp _timeout;       /**< Timeout value in seconds. If 0, timeout is disabled. */
    ev_tstamp _last_activity; /**< The loop's clock (`ev_clock_now()`), not its time of day, at the last activity; `0`: none. */

public:
    /**
     * @brief Constructor that initializes the timeout.
     * @param timeout Initial timeout value in seconds. A value of `0.0` or less disables the timeout initially.
     *                The timer is started if `timeout` is greater than `0.0`.
     */
    explicit with_timeout(qb::duration timeout = std::chrono::seconds(3))
        : _timeout(timeout > qb::duration::zero() ? qb::detail::to_ev_seconds(timeout) : 0.) // disabled: zero, as `getTimeout()` says
        , _last_activity(0) {
        if (_timeout > 0.)
            this->_async_event.start(_timeout); // `event::timer::start` refreshes the loop's clock first
    }

    /// An io object that its timer's handler destroys is not read when that handler returns (`on(event::timer&)`): the
    /// dispatch is told of its end here, while its listener stands.
    ~with_timeout() {
        if constexpr (detail::timeout_of_io_object<_Derived>) {
            if (detail::thread_loop().serving != nullptr)
                detail::thread_listener()._dispatched_object_ends(this->_async_event._interface);
        }
    }

    /**
     * @brief Records an activity: a reading of the loop's clock, against which the timer's fire measures the time left.
     * @details This method should be called by the derived class whenever an activity occurs
     *          that should reset the timeout countdown (e.g., receiving data, user input).
     *          It sets `_last_activity` to `ev_clock_now()`, the clock the loop's timers run on: one read, the watcher untouched.
     */
    void
    updateTimeout() noexcept {
        // Never the loop's time of day (`ev_now()`): a step of the wall clock moves it, and the timeout with it (Huly QB-1194).
        _last_activity = ev_clock_now();
    }

    /**
     * @brief Sets a new timeout value and restarts the timer.
     * @param timeout New timeout duration. If zero or negative, the timer is stopped (disabled) and `getTimeout()` is zero.
     *                Otherwise, the timer is configured with the new timeout and started.
     *                The activity is recorded too, as `updateTimeout()` records it (a reading of the loop's clock).
     */
    void
    setTimeout(qb::duration timeout) noexcept {
        _timeout = timeout > qb::duration::zero() ? qb::detail::to_ev_seconds(timeout) : 0.;
        if (_timeout > 0.) {
            _last_activity = ev_clock_now();
            // Re-armed by `start`, which reads the loop's clock first: `set` would restart an armed watcher as of the last pass.
            this->_async_event.stop();
            this->_async_event.start(_timeout);
        } else
            this->_async_event.stop();
    }

    /**
     * @brief Gets the current configured timeout duration.
     * @return Current timeout as a `qb::duration` (zero if disabled).
     */
    [[nodiscard]] qb::duration
    getTimeout() const noexcept {
        return qb::detail::from_ev_seconds(_timeout);
    }

private:
    friend class listener::RegisteredKernelEvent<event::timer, with_timeout>;

    /**
     * @brief Internal timer event handler, called by the listener when the `event::timer` expires.
     * @param event The `event::timer` that was triggered.
     * @details With no activity recorded the fire IS the timeout -- the timer was armed for it, by the constructor or by
     *          hand -- and no clock is read (every `async::callback`). Otherwise, if `_timeout` has passed since `_last_activity`
     *          on the loop's clock, it calls the `on(event::timer&)` method of the `_Derived` class -- the activity spent:
     *          the fires that follow read no clock until one is recorded again --; if not, it reschedules the
     *          timer for the time left, on that clock: a step of the time of day moves neither (Huly QB-1194).
     *          What the derived handler throws terminated the process under this function's `noexcept` (Huly QB-1283).
     *          An io object's timer -- a session's inactivity timeout -- is one of its handlers: the exception is
     *          contained here and does what its data path's does (`detail::timeout_of_io_object`: a connection ends
     *          with `handler_error`, on each of its io bases when it is on two; an object that serves every peer -- a
     *          datagram object, an acceptor -- goes on, its timer armed again with its timeout when the handler had not
     *          re-armed it (one throw stopped a periodic sweep for good) -- unless the handler had ended it, which
     *          stands), since the handler that stopped part-way left it with no inactivity bound at all.
     *          Any other object's -- nothing of this class runs after the handler -- reaches the listener, which
     *          contains it, logs it with its `what()`, and goes on; its timer is not re-armed by the fire, as after a
     *          handler that returns without re-arming it.
     */
    void
    on(event::timer &event) {
        ev_tstamp after = 0.;
        if (_last_activity != 0.) {
            after = _last_activity - ev_clock_now() + _timeout;
            // An activity whose timeout this fire finds behind it is spent (Huly QB-1284): the clock only grows and
            // the timeout changes only with a new activity (`setTimeout()`), so every later fire is behind it too --
            // the timeout itself, until an activity is recorded again. Cleared before the handler, which may record
            // one or end the object: a timer its handler arms again by hand read the clock at every fire for an
            // activity recorded once.
            if (after <= 0.)
                _last_activity = 0.;
        }

        if (after <= 0.) {
            // An object its handlers may destroy (`destructible_in_handlers`): a frame of it around the handler -- its
            // own, or the one of its stack it is under. Nothing for any other object.
            [[maybe_unused]] const auto frame = detail::frame_for(Derived);
            if constexpr (detail::timeout_of_io_object<_Derived> && detail::after_throw_of<_Derived> == detail::after_throw::goes_on) {
                // An object that serves every peer goes on, and its timer with it (Huly QB-1283): the handler
                // that threw before re-arming it -- a periodic sweep, an eviction -- left it disarmed for good.
                try {
                    Derived.on(event);
                } catch (...) {
                    // Only an object its handler did not end goes on: one it disconnect()ed is disposed
                    // of at its next dispatch, and a timer armed again would fire on it after its end. The object is
                    // read after its handler, so the listener is asked first whether it lives (Huly QB-1284): its
                    // timer's registration leaves the listener when the object ends, whatever its type -- one that
                    // opted in (`destructible_in_handlers`) or not, which 3.3.0 let end in this handler when it
                    // returned. Ended, or its registration detached by a clear(): nothing of it is read. Alive may be
                    // an object built in the ended one's storage, registered where the ended one was: it is read as
                    // any live object of this type -- its own timer is armed by its constructor when it has a
                    // timeout, so the lines below arm nothing for it, and it is not ended.
                    if (!listener::current.template _dispatching_for<event::timer, with_timeout>(*this)) [[unlikely]] {
                        detail::log_handler_exception("on(event::timer)",
                                                      "its timer is no longer registered with this thread's listener -- the object "
                                                      "ended in the handler, or the handler cleared the listener: nothing of it is read");
                        return;
                    }
                    detail::closed_by_a_handler::after(Derived); // before its timer is armed again: one it closed has ended
                    if (detail::goes_on_after_its_timer(Derived)) {
                        detail::log_handler_exception("on(event::timer)", "the object goes on, its timer armed again: it serves every peer");
                        if (_timeout > 0. && !this->_async_event.is_active())
                            this->_async_event.start(_timeout);
                    } else
                        detail::log_handler_exception("on(event::timer)", "the object ends: it had ended before its handler threw");
                }
            } else if constexpr (detail::timeout_of_io_object<_Derived>) {
                try {
                    Derived.on(event);
                } catch (...) {
                    // Ended only where it is still there: 3.3.0 let any object end in this handler (Huly QB-1424).
                    if (!detail::thread_listener()._dispatched_object_lives()) [[unlikely]] {
                        detail::log_handler_destroyed_its_object("on(event::timer)");
                        return;
                    }
                    if constexpr (detail::timeout_of_two_io_bases<_Derived>)
                        detail::end_each_base_on_timer_exception(Derived);
                    else
                        detail::end_on_handler_exception(qb::detail::reach<detail::session_io_base_t<_Derived>>(Derived), "on(event::timer)");
                }
            } else
                Derived.on(event);
            // A handler that closed the transport of its object -- a connection found idle -- ended it (Huly QB-1424). The
            // object is read only where it is still there: 3.3.0 let any end in this handler.
            if constexpr (detail::timeout_of_io_object<_Derived>) {
                if (detail::thread_listener()._dispatched_object_lives())
                    detail::closed_by_a_handler::after(Derived);
            }
        } else {
            this->_async_event.set(after);
            this->_async_event.start();
        }
    }
};

namespace detail {
/**
 * @brief An object as its datagram transport: `transport::udp`, the base of its class -- qb's own, whose private
 *        members the async layer asks through `write_pass_access` and `output_access`. NO CANDIDATE for a class that is
 *        not built on it (Huly QB-1284): every question below is asked through this, so none is answered by a member
 *        found by its name -- a transport of the program's own, a stream object, whatever they declare and under
 *        whatever name, are asked nothing here and keep what 3.3.0 gave them. (Called on any class, this handed the
 *        object itself where it had no such base: a number named `head_writes_on` in a program's transport was read as
 *        the head's answer, and a stream object's own `out_as_it_stands()` was called.)
 */
struct datagram_transport_fn {
    template <typename T>
    requires qb::detail::derives_from<qb::io::transport::udp, T>
    [[nodiscard]] constexpr auto &
    operator()(T &object) const noexcept {
        return qb::detail::class_part<qb::io::transport::udp>(object);
    }
};
inline constexpr datagram_transport_fn datagram_transport{};

/**
 * @brief How the async layer reaches what a datagram transport keeps for it (`transport::udp`): the request
 *        (`write_pass_request`), how many later tries the head of its queue has had, and whether a write of a head
 *        kept for a would-block may be taken now -- the transport's own members, which it befriends this for.
 */
struct write_pass_access {
    /// Count the queue consumed by the selected write(), with the same access the first write had.
    template <typename T>
    [[nodiscard]] static std::size_t
    queued(T &object) noexcept {
        if constexpr (std::is_base_of_v<io<T>, T>)
            return io<T>::qb_queued(object);
        else
            return output<T>::qb_queued(object);
    }

    template <typename T>
    [[nodiscard]] static auto
    of(T &component) noexcept -> decltype((datagram_transport(component)._write_pass)) {
        return datagram_transport(component)._write_pass;
    }
    template <typename T>
    [[nodiscard]] static auto
    head_writes_on(T &component) noexcept -> decltype(datagram_transport(component).head_writes_on()) {
        return datagram_transport(component).head_writes_on();
    }
    template <typename T>
    [[nodiscard]] static auto
    head_tries(T &component) noexcept -> decltype((datagram_transport(component)._head_tries)) {
        return datagram_transport(component)._head_tries;
    }
    template <typename T>
    [[nodiscard]] static auto
    kept_head_may_leave(T const &component) noexcept -> decltype(datagram_transport(component).kept_head_may_leave()) {
        return datagram_transport(component).kept_head_may_leave();
    }
};

/**
 * @brief How `publish()` names a component's output for operands it REFUSED -- a component that has ended or is
 *        ending, a queue at its cap: what its `out()` returns, and nothing begun in it (Huly QB-1284).
 * @details A stream's `out()` is its buffer: naming it changes nothing. A datagram transport's `out()` BEGINS a
 *          datagram when none is pending -- a record with no payload yet, sent as an EMPTY datagram if nothing is
 *          appended to it. Named for operands that were refused, that record stayed queued: it left in the dispatch
 *          that ended the object -- a handler that disconnects, then publishes --, or when the object was started
 *          again. `transport::udp` hands its proxy as it stands instead (`out_as_it_stands()`, its own member, which
 *          it befriends this for); any other component is asked its `out()`, as before, and compiles nothing more.
 */
struct output_access {
    /// The transport's own member, named in this declaration as `write_pass_access` names the request: absent, or
    /// out of reach, the overload is no candidate.
    template <typename T>
    [[nodiscard]] static auto
    handed(T &component) noexcept -> decltype(datagram_transport(component).out_as_it_stands()) {
        return datagram_transport(component).out_as_it_stands();
    }

    template <typename T>
    [[nodiscard]] static decltype(auto)
    as_it_stands(T &object) {
        auto &component = component_of(object);
        if constexpr (requires {
                          { handed(component) } -> std::same_as<decltype(component.out())>;
                      })
            return handed(component);
        else
            return component.out();
    }

    /// One operand of a publish appended to `queue` through the output's own `append()`, which answers what its
    /// `operator<<` keeps to itself -- whether the operand was `taken`, and whether what refused it was the
    /// write-buffer cap (`capped`): `transport::udp`'s proxy, whose private member this names in its declaration, as
    /// `handed()` does. An output that has none is no candidate (`answers_what_it_took`).
    template <typename Queue, typename T>
    [[nodiscard]] QB_GNU_ALWAYS_INLINE static auto
    appended(Queue &queue, T &&operand) -> decltype(queue.append(std::forward<T>(operand))) {
        return queue.append(std::forward<T>(operand));
    }

    /// The seals the async layer makes of a datagram transport's datagram under construction (Huly QB-1284):
    /// at the object's end and start, and at the end of each publish expression (`seal()`); at its
    /// beginning, which also says whether a datagram WAS under construction -- complete now, for the loop to write
    /// (`seal_completes()`, `datagram_builder`); the cut of a publish expression's datagram, and of the raw build its
    /// handler left when it threw (`cut()`); and whether the record `out()` would begin passes the write-buffer cap --
    /// for `publish()` with no operand. The transport's own members, named in each declaration as above.
    template <typename T>
    static auto
    seal(T &component) noexcept -> decltype(datagram_transport(component).seal_datagram()) {
        datagram_transport(component).seal_datagram();
    }
    template <typename T>
    [[nodiscard]] static auto
    seal_completes(T &component) noexcept -> decltype(datagram_transport(component).datagram_begun()) {
        auto &queue = datagram_transport(component);
        // Usually the last expression sealed it. Only a remembered place needs checking against the queue.
        const bool begun = queue.datagram_place() != queue.kNoPendingMessage && queue.datagram_begun();
        queue.seal_datagram();
        return begun;
    }
    template <typename T>
    static auto
    cut(T &component) noexcept -> decltype(datagram_transport(component).cut_datagram()) {
        datagram_transport(component).cut_datagram();
    }
    template <typename T>
    [[nodiscard]] static auto
    begins_past_the_cap(T const &component) noexcept -> decltype(datagram_transport(component).begins_past_the_cap()) {
        return datagram_transport(component).begins_past_the_cap();
    }
    /// Whether `more` octets pass the write-buffer cap behind what is queued to leave: the marks of cut raw builds, which
    /// leave with nobody, take nothing of it.
    template <typename T>
    [[nodiscard]] static auto
    passes_the_cap(T const &component, std::size_t const more, std::size_t const max_write) noexcept
        -> decltype(datagram_transport(component).passes_the_cap(more, max_write)) {
        return datagram_transport(component).passes_the_cap(more, max_write);
    }
    /// One more datagram read and dropped (`dropped_reads()`): the object's protocol refused it.
    template <typename T>
    static auto
    count_dropped_read(T &component) noexcept -> decltype(static_cast<void>(++datagram_transport(component)._dropped_reads)) {
        ++datagram_transport(component)._dropped_reads;
    }
    /// Where the datagram under construction lies in the queue: what the builder compares with the place
    /// its last take went to.
    template <typename T>
    [[nodiscard]] static auto
    place(T const &component) noexcept -> decltype(datagram_transport(component).datagram_place()) {
        return datagram_transport(component).datagram_place();
    }
};

/**
 * @brief A component whose output answers what became of an operand appended to it: a datagram transport's
 *        (`transport::udp`). Its `publish()` and `operator<<` then return a `datagram_builder`, which appends the
 *        operands one by one and reads each answer (Huly QB-1284); any other component compiles
 *        the code it always did. Spelled over the type, as `asks_write_passes` is.
 */
template <typename T>
concept has_datagram_output = requires(component_t<T> &component, char octet) {
    { output_access::appended(datagram_transport(component).out(), octet).taken } -> std::convertible_to<bool>;
    { output_access::appended(datagram_transport(component).out(), octet).capped } -> std::convertible_to<bool>;
};
/// The transport is asked first: a stream object's class is not asked for its `out()` here, where it may have no type yet
/// (`class_operations::shows_its_out()`). A datagram class's that has none yet is found by the builder.
template <typename T>
concept answers_what_it_took = has_datagram_output<T> && !class_operations::shows_its_out<T>();

/**
 * @brief An object whose component is built on qb's datagram transport (`transport::udp`): the one that is given a
 *        datagram object's WRITE PASS -- what is queued behind a datagram is written on in the same pass, and a
 *        datagram the transport retired is answered as nothing (`ErrDatagramDropped`) (Huly QB-1284). Asked of qb's own
 *        base. `has_reset_on_pending_read` is 3.3.0's trait and keeps 3.3.0's meaning -- each read is one datagram --:
 *        a transport of the program's own that declares it has its `write()` called once a writability, and an answer
 *        of its `write()` below zero is an error, as in 3.3.0.
 */
template <typename T>
concept built_on_the_datagram_transport = requires(component_t<T> &component) { datagram_transport(component); };

/// An integral type that is read as a character or a truth value, never as a number: `bool`, `char` and the wide and
/// Unicode character types. Not `signed char` nor `unsigned char`, which are `int8_t` and `uint8_t`.
///
/// Two of its arms name a type that a dialect may not have, and each is guarded for that (Huly QB-1284);
/// a build of the tests compiles them in each of those dialects its compiler has a switch for
/// (tests/io/system/udp/dialects):
///  - `char8_t` is a keyword only where `__cpp_char8_t` is defined -- the standard's feature-test macro: the name
///    cannot be written where it is none. Under `-fno-char8_t` (g++, clang) and `/Zc:char8_t-` (cl, clang-cl) -- C++20
///    switches a code base that passes `u8""` literals as `char const *` builds with -- the name is not declared, and
///    named here unguarded, it stopped every translation unit that includes an async header from
///    compiling there, a datagram in it or not.
///  - `wchar_t` is a type of its own everywhere but under MSVC's `/Zc:wchar_t-`, where it is a typedef of `unsigned
///    short`: named there unguarded, the arm read `std::uint16_t` -- a count -- as a character, and `publish(data,
///    std::uint16_t{n})` was two operands, the text and the count's digits, where every other dialect refuses it. The
///    arm asks the TYPE, and no macro: it answers as a test of `_MSC_VER` / `_NATIVE_WCHAR_T_DEFINED` would
///    on cl and clang-cl in each dialect, and rightly where those macros do not tell -- clang targeting MSVC without
///    its Microsoft extensions (`-fno-ms-extensions`) defines `_MSC_VER` and not `_NATIVE_WCHAR_T_DEFINED`, and
///    `wchar_t` is a type of its own there.
template <typename T>
concept reads_as_a_character =
    std::is_same_v<T, bool> || std::is_same_v<T, char> || (!std::is_same_v<wchar_t, unsigned short> && std::is_same_v<T, wchar_t>)
#ifdef __cpp_char8_t
    || std::is_same_v<T, char8_t>
#endif
    || std::is_same_v<T, char16_t> || std::is_same_v<T, char32_t>;

/// What a count of octets may be passed as: an integer that is no character type nor `bool`, or an unscoped
/// enumeration. A character is none (Huly QB-1284): `publish("PONG", Protocol::end)` -- the end byte of qb's
/// own line protocols is a `char` --, `publish(text.c_str(), '\n')` and `publish("on=", true)` have one reading, two
/// operands, on a datagram object as on a stream object, which compiles the same line.
template <typename Size>
concept counts_octets =
    (std::is_integral_v<Size> && !reads_as_a_character<Size>) || (std::is_enum_v<Size> && std::is_convertible_v<Size, std::size_t>);

/**
 * @brief Two arguments that read as a transport's `publish(data, size)`: a pointer to `char` -- a string literal, a
 *        `char` array, `text.data()` -- and a count of octets -- an integer that is no character type nor `bool`
 *        (`counts_octets`). A datagram component's variadic `publish()` refuses the pair at compile time (Huly
 *        QB-1284): it would publish the text and the number's digits, never `size` octets at `data`.
 */
template <typename Data, typename Size>
concept reads_as_data_and_size =
    std::is_pointer_v<std::decay_t<Data>> && std::is_same_v<std::remove_cv_t<std::remove_pointer_t<std::decay_t<Data>>>, char>
    && counts_octets<std::remove_cvref_t<Size>>;

template <typename Component>
void
cut_datagram_under_construction(Component &component) noexcept {
    if constexpr (answers_what_it_took<Component>)
        output_access::cut(component);
    else
        static_cast<void>(component);
}

/**
 * @brief A datagram object's protocol refused the datagram it was handed (Huly QB-1381) -- a header that announces
 *        nothing, a frame past `max_message_size()` or longer than what is pending --: the datagram is its sender's alone,
 *        and the object serves every peer. What is left of it is dropped with the protocol's partial state, the drop is
 *        counted (`transport::udp::dropped_reads()`), and the protocol frames the next one. The messages it held before
 *        the refusal were handed over, and what their handlers queued leaves.
 */
template <typename Component>
QB_NOINLINE QB_COLD void
drop_refused_datagram(Component &component, IProtocol &protocol) noexcept {
    class_operations::reset_input(component);
    datagram_refusal::forget(protocol);
    if constexpr (built_on_the_datagram_transport<Component>)
        output_access::count_dropped_read(component);
}

/**
 * @brief The exceptions in flight on this thread: `std::uncaught_exceptions()`, which a publish expression of a
 *        datagram object reads at its two ends (where it begins, where it ends). On Apple's platforms the standard's function
 *        calls libc++abi's `__cxa_uncaught_exceptions()`, public in its `<cxxabi.h>`: called here it is five
 *        instructions fewer a read (single-stepped, arm64). Everywhere else the standard's own.
 */
[[nodiscard]] inline int
exceptions_in_flight() noexcept {
#if defined(__APPLE__) && __has_include(<__cxxabi_config.h>) /* libc++abi's header: a library's macro follows a build's mode */
    return static_cast<int>(abi::__cxa_uncaught_exceptions());
#else
    return std::uncaught_exceptions();
#endif
}

/// Whether a class is a template's over types: a call that looks a name up among the namespaces and classes of an object
/// of such a class completes those types, which the class may only name.
template <typename T>
inline constexpr bool names_types = false;
template <template <typename...> class Template, typename... Types>
inline constexpr bool names_types<Template<Types...>> = true;

/// Whether the program has a free `operator<<` that takes `Builder` itself for its stream and this operand, const: a
/// template over the stream. Found by the operand's namespace alone (a call by its name, as no expression spells it), and
/// told from an operator for the object's class, which a builder converts to, by what it returns.
template <typename Builder, typename T>
concept put_by_its_program = requires(Builder &builder, std::remove_reference_t<T> const &operand) {
    { operator<<(builder, operand) } -> std::same_as<Builder &>;
};

/// The `<<` of a datagram's builder, in a base of it: an operator of the program's own for any stream is preferred to
/// it, as it is to the object's.
template <typename Builder>
struct takes_operands {
    template <typename T>
    requires(!put_by_its_program<Builder, T>)
    Builder &
    operator<<(T &&operand) & {
        static_assert(!Builder::template is_the_objects_own<T>(),
                      "this class has an operator<< of its own for this operand, which takes the object: past the first operand "
                      "of `object << a << b` the operand is given to the datagram, no longer to the object (3.4). Give the "
                      "datagram the text that operator writes; or, for a type of the program's, write the operator beside the "
                      "type as a template over its stream -- template <class S> S &operator<<(S &, T const &)");
        return static_cast<Builder &>(*this).take(std::forward<T>(operand));
    }
    /// What `publish()` or a `<<` of the expression returned is a value, which no `Stream &` binds: the operand is put into
    /// it as into an lvalue, by the program's operator where it has one, and the datagram goes on in the value returned. A
    /// name bound to that -- `auto &&d = object << a << b;` -- holds the datagram, as one bound to `object << a` does, and
    /// `auto &d` compiles for neither.
    template <typename T>
    QB_GNU_ALWAYS_INLINE Builder
    operator<<(T &&operand) && {
        auto &builder = static_cast<Builder &>(*this);
        static_cast<void>(builder << std::forward<T>(operand));
        return Builder(std::move(builder));
    }
};

/**
 * @brief ONE datagram of a datagram object: what one publish expression appends -- `*this << a << b`, `publish(a, b)
 *        << c`, `publish() << a` -- or one builder held by name during its lifetime (`auto &&d = publish(); d << a; d
 *        << b;`), whole or not at all (Huly QB-1284). What `operator<<` and `publish()` of a
 *        datagram component (`answers_what_it_took`: `async::output<>` / `async::io<>` over `transport::udp`) return,
 *        as a prvalue: it ends with the full expression, or with the scope of the name it is bound to. `auto &&d` and
 *        `auto d` (guaranteed elision) hold it by name as `publish()` returns it; `const auto &d` holds it too, takes
 *        no `<<`, and delays its end -- the writability it asks, the cap's end -- to that scope's end; `auto &d` does
 *        not compile. A `<<` on what an expression holds gives the datagram on BY VALUE, so a name bound past a second
 *        operand is one of these too: `auto &&d = *this << a << b; d << c;` is one datagram, `auto &d` compiles nowhere.
 *        Never copied, moved by that `<<` alone, and not for applications to name -- what they do with it
 *        is `<<`. `publish` unqualified is the async base's where a class brings it into its scope:
 *        `async::udp::server` and `client` do; a class of an application's own over an async base and the transport,
 *        which both declare the name, writes `using qb::io::async::io<Mine>::publish;` (or `output<Mine>`) -- and
 *        `*this << a` compiles everywhere (the name was ambiguous in the two classes).
 * @details
 *   - Its construction SEALS what was open -- a raw `out()` build, a datagram that something interrupted -- and asks
 *     the loop to write what that seal completed, which no one else asks for: two statements, two events,
 *     two handlers are two datagrams, whatever the loop does between them.
 *   - Every operand passes the admission of `publish()`: refused once the object has ended or is ending, refused for
 *     the write-buffer cap when its queue is at it, and refused after a refusal of this builder. A refusal -- that, or
 *     the transport's: past `MaxDatagramSize`, past the cap (`EMSGSIZE`) -- CUTS the datagram: what this builder
 *     appended is removed, the datagrams queued before it are left as they were, and every later operand is refused.
 *   - Its end: unwound by an exception -- an operand's put that threw, or anything that unwinds the expression or the
 *     scope of its name, `*this << a << f()` with `f()` throwing -- the datagram is cut; otherwise it is sealed,
 *     complete. The loop is asked for writability for what THIS builder took and is still queued, never for a size of
 *     the queue, never for an EMPTY queue: an operand, or the record `publish()` with no operand
 *     began, unless a refusal cut it; and what a seal not its own -- `publish_to()`, another destination, a `write()`
 *     in its lifetime -- completed of it, which no later cut removes: the normal end and an end by unwinding ask for
 *     that alike (it stayed queued with no asker). A datagram cut asks nothing -- no write pass, no
 *     `event::eos` --, whatever cut it: a refusal, or the throw of an operand's PUT, which the transport cuts for and
 *     after which the builder holds nothing taken and refuses what follows, the throw caught in its scope or not
 *     (it asked for a datagram it never kept); nor does one a `write()` in its scope sent, nor an object
 *     that has ended or is ending (`output<>`'s writability STARTS its watcher, which would drop the end's event).
 *     Either way, an operand refused
 *     for the cap ends the object (`buffer_overflow`), LAST, for that reason. What tells the two ends apart is
 *     `std::uncaught_exceptions()`, read at the construction and at the end: a datagram built in a destructor that
 *     runs during another exception's unwinding ends as a normal one, and leaves.
 *   - Nothing in its end throws or runs a handler: the end of the object is `disconnect()`, an event fed to the
 *     object's watcher for its loop's next dispatch (`detail::feed_own_watcher()`).
 *   - It refers to its object: never past the object. Its datagram is one only while nothing else touches the
 *     object's datagram: an operand whose evaluation publishes to the same object, another expression or a second
 *     builder alive at once (whose construction seals this one's record), `publish_to()`, another destination or a
 *     `write()` seals it there -- what follows is a datagram of its own, what it took before stays queued, complete
 *     --, and a raw `out()` append goes INTO it. All of that from a statement, or from an operand's EVALUATION. An
 *     operand's PUT is another moment: what writes it into the queue -- the pipe's `put`, or a
 *     `qb::allocator::pipe<char>::put<T>` of an application's own -- appends to the pipe it is given, and touches
 *     nothing of the transport it is put into nor of the async object over it: no publish to it, no raw `out()`
 *     append, no `publish_to()`, no other destination, no `write()`, no read, no `close()` (`transport::udp`'s doc:
 *     the record is half-written while the put runs). A build without NDEBUG asserts it WHERE the touch is made
 *     (an assert once the put had returned sees neither a raw append nor a touch that a throw
 *     followed; a put that feeds this very builder once its admission refuses is a touch too -- the refusal CUTS the
 *     datagram under the put, and the transport stops it there); in a release build it is undefined.
 *   - A publish EXPRESSION must not contain a `co_await`, nor an operand that runs the loop (a nested `run()`,
 *     qbm-redis's `Redis::await()`), and a builder held by name must not be held across either: the builder lives
 *     across the suspension, and the datagram MAY be split there -- a write pass or a read the loop makes seals it,
 *     the head leaves alone and what follows is a datagram of its own; a loop that touched nothing of the object
 *     leaves it one. A coroutine frame destroyed at that suspension ends the builder as a normal end -- the head
 *     leaves -- unless it is destroyed while another exception unwinds, which cuts it; the object must outlive the
 *     frame. A build without NDEBUG checks the rule: at each operand and at a normal end the builder
 *     asserts that no pass of its loop ran since its construction -- keyed on the loop's iteration count, an aid and
 *     no guarantee: a pass the listener makes without the loop (a core's cadence between two polls) is not seen -- so
 *     under a `VirtualCore` the SAME misuse may stop one run and pass another, as a poll fell inside it or not --,
 *     and an end by unwinding is not checked; the counts are kept outside the builder, whose layout NDEBUG leaves
 *     alone, and a program whose translation units disagree on NDEBUG is never stopped for it: a builder is checked
 *     against its own pass or not at all -- whichever unit's constructor, `operator<<` and destructor the linker kept
 *     for it: the check reads the table only for a builder its own constructor marked. Await into a
 *     local first: `auto v = co_await f(); *this << a << v;` -- and on an object that READS (`async::io<>`: every read
 *     that delivers makes its sender the destination), save the source before the await and publish to it after, or
 *     the answer goes to the sender of the LAST datagram read: `auto to = getSource(); auto v = co_await f();
 *     setDestination(to); *this << a << v;` -- `to` a COPY (`const auto &to` names the object's own source, which
 *     every read rewrites), and the object's destination from then on, until its next read that delivers: what a
 *     timer or another coroutine publishes meanwhile goes to `to`. Where the destination must stay what it is,
 *     `publish_to(to, data, size)` then `ready_to_write()`.
 *   - The class is a member of a template and none itself: the types the program's class was given are not looked
 *     into where an operand is put into it.
 * @tparam Base The async base it serves: `output<Object>` or `io<Object>`, which befriends it.
 * @tparam Object The datagram object, derived from `Base`.
 * @tparam ByTheObject The object's `<<` began it -- in 3.3.0 that returned the object, whose own operators took what
 *         followed --, not `publish()`, which returned the raw output. In the type: nothing of it is stored or tested.
 */
template <typename Base, typename Object, bool ByTheObject = false>
struct datagram_builder_of {
    class type;
};
template <typename Base, typename Object, bool ByTheObject = false>
using datagram_builder = typename datagram_builder_of<Base, Object, ByTheObject>::type;

template <typename Base, typename Object, bool ByTheObject>
class datagram_builder_of<Base, Object, ByTheObject>::type
    : public takes_operands<typename datagram_builder_of<Base, Object, ByTheObject>::type> {
    Base       &_object;
    std::size_t _record = 0;      ///< The place of the datagram under construction its last take went to (`mind_its_take()`).
    int         _unwinding;       ///< `std::uncaught_exceptions()` at the construction: what tells an end by unwinding.
    bool        _took    = false; ///< What this builder appended is queued: an operand taken, or the record `publish()` began.
    bool        _kept    = false; ///< ... and a seal not its own completed a datagram of it: queued, whatever is cut after.
    bool        _refused = false; ///< An operand of this builder was refused: the datagram is cut, the rest refused.
    /// Two marks in ONE octet, which every constructor clears with the three flags above (one store of four octets, as
    /// before): `capped` -- the refusal was for the write-buffer cap, and the object ends with the builder --, and
    /// `checked` -- a constructor compiled WITHOUT NDEBUG kept this builder's pass (`keep_its_pass()`), so what the
    /// debug check reads is this builder's own entry, or nothing --, and `given` -- a `<<` gave the datagram on by value:
    /// this one refuses what follows and its end does nothing. One octet for them: the builder keeps
    /// its 24 octets in every build mode, and a release build executes no instruction more (counted, g++ 14 and clang
    /// 19: a flag of its own made it 32 octets, a state of three values and two bit-fields cost clang one to two
    /// instructions on the path that refuses nothing).
    std::uint8_t                  _marks = 0;
    static constexpr std::uint8_t capped = 1, checked = 2, given = 4;
    static_assert(capped == 1, "the cap's mark is written as static_cast<std::uint8_t>(bool)");

    struct operands_t {};
    struct begin_t {};
    friend Base;
    friend takes_operands<type>;

    [[nodiscard]] auto &
    component() noexcept {
        return component_of(qb::detail::reach<Object>(_object));
    }

    /// Whether the class has an `out()` of its own after all: its type deduced below the handler that publishes, the
    /// constraint did not see it. The operands go to that queue, as those of `publish()` do, and this builder's datagram
    /// has none.
    [[nodiscard]] static constexpr bool
    to_its_own_queue() noexcept {
        return class_operations::declared<operation::out, Object>();
    }
    template <typename... T>
    void
    put_in_its_own_queue(T &&...operands) {
        Object &object = qb::detail::reach<Object>(_object);
        static_cast<void>(_object.template qb_publish<std::remove_reference_t<decltype(object.out())>, true>(std::forward<T>(operands)...));
    }

    /// Whether the object has ended or is ending: what the admission refuses, and what is asked nothing.
    [[nodiscard]] bool
    ending() const noexcept {
        return _object._is_disposed || _object._reason;
    }

    /// What this builder took is no longer in the datagram under construction: a seal not its own -- `publish_to()`,
    /// another destination, a `write()` -- completed it, and it is queued whatever is cut after (`_kept`).
    /// Told by the place of the datagram under construction, no longer the one its last take went to.
    void
    mind_its_take() noexcept {
        if (_took && unlikely(output_access::place(component()) != _record))
            _kept = true;
    }

    /// Its loop's iteration count -- 0 once the thread's loop is gone (Huly QB-1246), whose count is read no more.
    [[nodiscard]] unsigned int
    loop_iteration() const noexcept {
        return thread_loop_gone() ? 0u : _object._async_event.loop.iteration();
    }

    /// The loop passes at which this thread's builders of this kind began, oldest first: what a build without NDEBUG
    /// checks an expression against. Kept OUTSIDE the builder, so that NDEBUG changes no layout (qb's rule:
    /// a consumer's NDEBUG is its own -- `scripts/check-abi-macro-split.py`). Bounded: a builder that finds it full is
    /// not checked. A Release build compiles NOTHING of it: the three functions below are called under
    /// `#ifndef NDEBUG` alone, and a member of a class template that nothing names is not instantiated -- neither they
    /// nor the table (called with empty bodies, MSVC emitted two of them for each base).
    struct began_at {
        type const  *builder;
        unsigned int pass;
    };
    struct passes_t {
        began_at     at[16];
        unsigned int count;
    };
    /// The table: a data member, `inline` and `QB_ABI_ANCHOR` as qb's other thread-locals in headers are -- one a
    /// thread across the shared images of a program --, never a function's local static, which clang and g++ may
    /// name apart for a class whose arguments carry libstdc++'s cxx11 tag: two tables in one program
    /// (`scripts/check-cross-compiler-statics.sh`). Constant-initialized, trivially destructible.
    QB_ABI_ANCHOR static inline thread_local passes_t _passes{};

    /// The entries of THIS address, a builder's that has ended: dropped (`keep_its_pass()`).
    void
    forget_what_this_address_left() noexcept {
        auto        &kept = _passes;
        unsigned int live = 0;
        for (unsigned int i = 0; i != kept.count; ++i) {
            if (kept.at[i].builder != this)
                kept.at[live++] = kept.at[i];
        }
        kept.count = live;
    }

    /// A build without NDEBUG: the pass this builder begins in, kept (`_passes`), unless the table is full -- and the
    /// builder MARKED (`checked`) when it is kept: the two functions below read the table for a marked builder alone.
    /// Every entry of THIS address goes first: a builder is being constructed here, so the one such an entry names has
    /// ended, and by an end that forgot nothing -- in a program whose translation units disagree on NDEBUG the linker
    /// keeps ONE destructor, which may be a Release unit's --: stale by construction (sixteen of them, one
    /// call site's, filled the table with one address, and the seventeenth expression of a correct program was read
    /// against the sixteenth's pass -- a false abort). The drop keeps the table for the builders that ARE checked; what
    /// keeps a builder from another's pass is the mark: a builder a RELEASE constructor made -- which keeps
    /// nothing, drops nothing, and clears the mark -- may be fed or ended by a Debug `operator<<` or destructor, each a
    /// weak symbol the linker resolves on its own, and was then read against the entry a Debug-made builder had left
    /// at its address.
    void
    keep_its_pass() noexcept {
        auto &kept = _passes;
        forget_what_this_address_left();
        if (kept.count != sizeof(kept.at) / sizeof(kept.at[0])) {
            kept.at[kept.count++] = began_at{this, loop_iteration()};
            _marks |= checked;
        }
    }

    /// A build without NDEBUG: the pass `from` began in is this builder's, which its datagram is given to.
    void
    keep_the_pass_of(type &from) noexcept {
        if (!(from._marks & checked))
            return;
        auto &kept = _passes;
        for (auto i = kept.count; i-- != 0;) {
            if (kept.at[i].builder == &from) {
                auto const pass = kept.at[i].pass;
                from.forget_its_pass();
                forget_what_this_address_left();
                kept.at[kept.count++] = began_at{this, pass};
                _marks |= checked;
                return;
            }
        }
    }

    /// A build without NDEBUG: the pass this builder began in, removed at its end -- either end. Nothing for a builder
    /// no checking constructor kept: an entry of its address is another builder's.
    void
    forget_its_pass() noexcept {
        if (!(_marks & checked))
            return;
        auto &kept = _passes;
        for (auto i = kept.count; i-- != 0;) {
            if (kept.at[i].builder == this) {
                for (--kept.count; i != kept.count; ++i)
                    kept.at[i] = kept.at[i + 1];
                return;
            }
        }
    }

    /// A build without NDEBUG checks the rule an expression is held to, at each operand and at a normal end:
    /// no pass of its object's loop since the construction -- a `co_await` resumed in a later pass, a nested `run()`.
    /// Keyed on the loop's iteration count (`ev_iteration()`), which every pass that runs the loop moves: a pass the
    /// listener makes without it (a core's cadence between two polls, nothing due) and a coroutine resumed again in
    /// the same drain are not seen -- an aid, not a guarantee, and under a `VirtualCore` the same misuse may stop one
    /// run and pass another: whether a poll fell inside it. An end by unwinding is not checked. Nor is a builder that
    /// no checking constructor kept (`checked`): a Release unit's, or one that found the table full.
    void
    ran_no_pass() const noexcept {
        if (!(_marks & checked))
            return;
        auto const &kept = _passes;
        for (auto i = kept.count; i-- != 0;) {
            if (kept.at[i].builder == this) {
                assert(loop_iteration() == kept.at[i].pass
                       && "a datagram publish expression was held across a pass of its loop: a co_await, or a nested run(), in it");
                return;
            }
        }
    }

    /// An operand whose PUT throws: the transport's guard has cut the datagram under construction, and what
    /// this builder took into it with it. The take's flag says so before anything reads it -- `unwound()`, or a later
    /// operand and the normal end when the throw is caught in the scope of a named builder: read as it stood, the cut
    /// was taken for a seal not the builder's own, and the loop asked for a datagram the builder never kept --, and
    /// every later operand is refused, as after any refusal: a suffix never leaves alone. A destructor, not a handler:
    /// nothing on the path of an operand that is put.
    struct until_put {
        type &builder;
        bool  put = false;
        ~until_put() {
            if (!put) {
                builder._took    = false;
                builder._refused = true;
            }
        }
    };

    /// The target of the two constructors below: what was open is sealed, and what that completed asked for.
    explicit type(Base &object) noexcept
        : _object(object)
        , _unwinding(exceptions_in_flight()) {
#ifndef NDEBUG // abi-lint: allow 3ed7c1121d5e writes the thread's pass table and this builder's `checked` mark: values Debug checks alone read
        keep_its_pass();
#endif
        if (unlikely(output_access::seal_completes(component())) && !ending())
            _object.ready_to_write();
    }

    /// `publish(a, b)`, `object << x`: the operands, in order. A throw out of this body runs the destructor
    /// ([except.ctor]): the datagram is cut and sealed, as for one an expression unwinds.
    /// Inline from the object's operator through the first take to the proxy. Leaving any one forwarder out of
    /// line gave a single operand the frame of the constructor or of the append again (clang arm64).
    template <typename... T>
    QB_GNU_ALWAYS_INLINE
    type(operands_t, Base &object, T &&...operands)
        : type(object) {
        if constexpr (ByTheObject)
            (begin_with(std::forward<T>(operands)), ...);
        else
            static_cast<void>((*this << ... << std::forward<T>(operands)));
    }

    /// The operand `object << operand` begins with: qb's `<<` was named for it, in the body of the object's own operator
    /// perhaps (`io<Mine>::operator<<(x)`), so nothing is asked of the object's. Given to the program's operator for any
    /// stream where there is one, taken otherwise.
    template <typename T>
    QB_GNU_ALWAYS_INLINE void
    begin_with(T &&operand) {
        if constexpr (requires(type &builder, std::remove_reference_t<T> const &put) {
                          { operator<<(builder, put) } -> std::same_as<type &>;
                      })
            static_cast<void>(*this << std::forward<T>(operand));
        else
            static_cast<void>(take(std::forward<T>(operand)));
    }

    /// `publish()` with no operand BEGINS the datagram -- alone, `publish();` queues an empty one --, for what the
    /// caller appends to the builder returned. Its admission is an operand's; where the record it would begin passes
    /// the write-buffer cap, the cap's refusal: nothing is begun, and the object ends.
    type(begin_t, Base &object)
        : type(object) {
        if constexpr (to_its_own_queue())
            put_in_its_own_queue();
        else {
            std::size_t cap;
            if (!admits(cap))
                return;
            if (unlikely(output_access::begins_past_the_cap(component()))) {
                refuse(true);
                return;
            }
            static_cast<void>(component().out());
            _took   = true;
            _record = output_access::place(component());
            if (unlikely(passes_its_own(cap)))
                refuse(true);
        }
    }

    /// The datagram given on to the value a `<<` returns: `from` refuses what follows, and its end does nothing. The mark
    /// `checked` is not copied: the entry of the pass table it speaks of is of `from`'s address.
    type(type &&from) noexcept
        : _object(from._object)
        , _record(from._record)
        , _unwinding(from._unwinding)
        , _took(from._took)
        , _kept(from._kept)
        , _refused(from._refused)
        , _marks(static_cast<std::uint8_t>(from._marks & capped)) {
#ifndef NDEBUG // abi-lint: allow 485b4e786d3c moves this datagram's entry in the thread's pass table: a value Debug checks alone read
        keep_the_pass_of(from);
#endif
        from._refused = true;
        from._marks   = given;
    }

    template <typename... T>
    QB_GNU_ALWAYS_INLINE static type
    of(Base &object, T &&...operands) {
        if constexpr (sizeof...(T) == 0)
            return type(begin_t{}, object);
        else
            return type(operands_t{}, object, std::forward<T>(operands)...);
    }

    /// The datagram cut -- and what this builder took into it with it --, and every later operand of it refused.
    void
    refuse(bool const for_the_cap) noexcept {
        output_access::cut(component());
        _took    = false;
        _refused = true;
        _marks |= static_cast<std::uint8_t>(for_the_cap); // `capped`, or nothing
    }

    /// `publish()`'s admission, for each operand and for the record `publish()` with no operand begins. The `cap` is asked
    /// here, once: the class's own where it names one, as in 3.3.0, or its transport's.
    [[nodiscard]] bool
    admits(std::size_t &cap) noexcept {
        if (unlikely(_refused))
            return false;
        if (unlikely(ending())) {
            refuse(false);
            return false;
        }
        cap = Base::qb_write_cap(qb::detail::reach<Object>(_object));
        // The marks of cut raw builds occupy space but do not count against this operand's cap.
        if (unlikely(component().pendingWrite() >= cap && output_access::passes_the_cap(component(), 1, cap))) {
            refuse(true);
            return false;
        }
        return true;
    }

    /// Whether what was just appended passes a cap that the class names itself: the transport's put holds its own alone.
    [[nodiscard]] bool
    passes_its_own([[maybe_unused]] std::size_t const cap) noexcept {
        if constexpr (Base::template qb_names_its_write_cap<Object>())
            return component().pendingWrite() > cap && output_access::passes_the_cap(component(), 0, cap);
        else
            return false;
    }

    /// The object ends for the write-buffer cap, as a stream object's publish past it does.
    void
    end_for_the_cap() noexcept {
        _object._system_error = 0;
        _object.disconnect(event::disconnect_reason::buffer_overflow);
    }

    /// The end by unwinding: the datagram cut, then sealed -- what follows begins its own --, and the loop asked for
    /// what a seal not its own completed of it before, unless the object is ending or the queue is empty.
    QB_GNU_ALWAYS_INLINE void
    unwound() noexcept {
        mind_its_take();
        output_access::cut(component());
        output_access::seal(component());
        took_nothing();
    }

    /// Nothing of this builder's is left in the record it sealed. An earlier seal may have kept a datagram
    /// of its own (`_kept`), and a refusal for the cap ends the object last. Inline both ends with the destructor:
    /// even a cold call that takes the builder made a single operand spill its record and test `given` (clang).
    QB_GNU_ALWAYS_INLINE void
    took_nothing() noexcept {
        if (_kept && !ending() && component().pendingWrite() != 0)
            _object.ready_to_write();
        if (_marks & capped)
            end_for_the_cap();
    }

public:
    type(type const &)            = delete; // the move is private: a `<<` gives the datagram on, nothing else does
    type &operator=(type const &) = delete;
    type &operator=(type &&)      = delete;

    /// The object, where what a `<<` on it returned is used as one: 3.3.0's `operator<<` returned the object. An
    /// operator of the program's own for any stream that is given the object -- its operand came first, `object << x`
    /// -- and returns its chain, `return stream << x.a << x.b;`, compiles as it did, and its chain is one datagram,
    /// which ends with that statement as any other does.
    [[nodiscard]]
    operator Object &() const noexcept {
        return qb::detail::reach<Object>(_object);
    }

    QB_GNU_ALWAYS_INLINE ~type() {
        if (_marks & given)
            return;
        if (unlikely(exceptions_in_flight() > _unwinding)) {
            unwound();
#ifndef NDEBUG // abi-lint: allow 47e8d5d30a47 removes this builder's entry from the thread's pass table: a value Debug checks alone read
            forget_its_pass();
#endif
            return;
        }
#ifndef NDEBUG // abi-lint: allow cc88a8bf5e59 asserts its pass, drops its entry from the thread's pass table: a value Debug checks alone read
        ran_no_pass();
        forget_its_pass();
#endif
        output_access::seal(component());
        // What it took is queued: nothing of it was refused -- a refusal takes back what was taken, the cap's too
        // (`refuse()`) --, so only an expression that took nothing has to ask about earlier seals and the cap.
        if (unlikely(!_took)) {
            took_nothing();
            return;
        }
        if (likely(!ending() && component().pendingWrite() != 0))
            _object.ready_to_write();
    }

    /// Whether `object << operand` is an operator of the program's own, which 3.3.0 called in a chain the object's `<<`
    /// began: qb's returns this class. Asked of each operand's type at compile time; of an object whose class is a
    /// template's over types, of its members alone (`names_types`).
    ///
    /// Refused, not called in the middle of a datagram: what such an operator publishes on the object is a datagram of its
    /// own, and joining it to the one under construction breaks it in four places. One that throws after it published
    /// has asked the loop for a datagram the cut then takes back (an `event::eos` for nothing); a `write()` in it moves the
    /// queue under the place that was kept; an operand too large in it goes unseen, and the rest leaves without it;
    /// another destination set in it loses both. A chain begun on the base, `base() << a << b`, is refused too: 3.3.0's
    /// `<<` returned the object there as well, and an operator that only forwards has the declaration of one that does not.
    template <typename T>
    [[nodiscard]] static constexpr bool
    is_the_objects_own() noexcept {
        if constexpr (!ByTheObject)
            return false;
        else if constexpr (names_types<Object>) {
            if constexpr (requires(Object &object, T &&operand) { object.operator<<(std::forward<T>(operand)); })
                return !std::is_same_v<decltype(std::declval<Object &>().operator<<(std::declval<T>())), type>;
            else
                return false;
        } else if constexpr (requires(Object &object, T &&operand) { object << std::forward<T>(operand); })
            return !std::is_same_v<decltype(std::declval<Object &>() << std::declval<T>()), type>;
        else
            return false;
    }

    /// Appends `operand` to the datagram, through the transport's own append, unless the admission refuses it. A put
    /// that throws leaves the builder with nothing taken and its later operands refused (`until_put`).
    template <typename T>
    QB_GNU_ALWAYS_INLINE type &
    take(T &&operand) {
#ifndef NDEBUG // abi-lint: allow bad462868931 an assert of this builder's pass: nothing returned or stored, no layout, no definition
        ran_no_pass();
#endif
        if constexpr (to_its_own_queue())
            put_in_its_own_queue(std::forward<T>(operand));
        else if (std::size_t cap; likely(admits(cap))) {
            mind_its_take();
            until_put  whole{*this};
            const auto answer = output_access::appended(output_access::as_it_stands(component()), std::forward<T>(operand));
            whole.put         = true;
            _took             = answer.taken; // refused: the transport's guard cut the datagram, what was taken too
            _record           = output_access::place(component());
            if (unlikely(!answer.taken)) {
                _refused = true;
                _marks |= static_cast<std::uint8_t>(answer.capped); // `capped`, or nothing
            } else if (unlikely(passes_its_own(cap)))
                refuse(true);
        }
        return *this;
    }
};

/**
 * @brief A datagram component whose object asks its loop for write passes (Huly QB-1284): its head may
 *        write on (`head_writes_on()`) and its transport keeps the request -- `transport::udp`, but on Windows, where
 *        no head writes on. Spelled over the type (MSVC 19.51 and requirements written on `*this`). Any other
 *        component compiles nothing of the request: no member, no test.
 */
template <typename T>
concept asks_write_passes = requires(component_t<T> &component) {
    { write_pass_access::head_writes_on(component) } -> std::same_as<bool>;
    write_pass_access::of(component);
};

/**
 * @brief The write passes a datagram object asks of its loop when the head of its queue writes on and no writability
 *        may ever be reported for it (Huly QB-1284): past a quarter of its send buffer
 *        charged, Linux neither reports an AF_UNIX datagram socket writable nor wakes it, while its sends succeed. A
 *        datagram queued outside a read dispatch -- from a timer, an actor's event, another object's handler --, or
 *        left by a pass that reached its budget, waited for the object's next read: for ever, for an object that only
 *        writes. So did a head kept for a would-block, once the peers that had filled the buffer had read part of it.
 * @details A timer, the object's own: kept by its transport, made at the first request, released with the transport
 *          -- no callback outlives the object --, and stopped when the object stops or ends (`withdraw()`).
 *
 *          `ask()` arms it with no delay. It fires at the loop's NEXT iteration, never in the pending pass that asked
 *          (an event fed there is invoked in the same pass, and a pass that asked again at each budget would never
 *          leave the loop to its other watchers). An iteration as any other: its due timers and its pending events
 *          are served, and its backend polled when that iteration polls -- under a core's cadence (`EVRUN_NOPOLL`
 *          between two polls) not every one does, and the request is served all the same. The fire feeds the
 *          object's io watcher a writability: the pass is the object's ordinary dispatch, with its accounting, its
 *          handlers and its end. One request per object and iteration, however often it is asked. The fire asks the
 *          queue again: an object that is stopped, or whose head no longer writes on -- written meanwhile --, is fed
 *          nothing.
 *
 *          `ask_later()` arms it with a delay, for a head a pass KEPT for a would-block: 1 ms, doubled each time that
 *          head is kept again, 50 ms at most, and from 1 ms again once a datagram has left the queue (the transport
 *          counts the tries of its head). A pass asked with no delay comes first: `ask()` re-arms a timer that was
 *          waiting. The fire of a later try asks the transport whether the head may leave now (Linux: the socket's
 *          own buffer has room). It may: the same writability is fed, and the pass that keeps the head again asks
 *          again. It may not: nothing is written, and the next try is armed. Twenty later tries a second at most for
 *          as long as a head stays kept: nothing spins, and a peer that reads is served within 50 ms. What the object
 *          publishes meanwhile is not held to that rate, by design: each `ask()` is a pass at the next iteration,
 *          which writes the kept head without asking first whether it may leave, and the later tries go on from the
 *          wait they had reached.
 *
 *          `ask_holding()` is `ask()` for a pass that HOLDS the object's reads: a pass ended on its budget, and what
 *          it left is written before the object reads again (`io<>::write_before_the_next_read()`), whatever the head
 *          and its family. The fire gives the reads back ITSELF, before it feeds the pass: the object reads again at
 *          the loop's next iteration unless the pass fed ends on its budget in its turn, and asks again. Nothing else
 *          has to happen for that -- no writability reported (Linux withholds an AF_UNIX datagram socket's until its
 *          peer has read: two objects at the ends of a socket pair, each with more than a budget for the other,
 *          waited for one for ever, neither reading), no datagram left to write (a handler that wrote what the pass
 *          left itself emptied the queue: the fire fed nothing, and nothing was watched), no dispatch served (one
 *          refused under a handler's own loop run leaves the reads watched).
 */
template <typename Component, typename Request>
class write_pass final
    : public Request
    , public with_timeout<write_pass<Component, Request>> {
    Component &_component;
    event::io &_watcher;
    bool       _later = false; ///< The timer is armed for a later try of a kept head, with its delay.
    /// Set while the pass asked holds the object's reads (`ask_holding()`): what gives them back, and its object.
    bool (*_reads_again)(void *) noexcept = nullptr;
    void *_reader                         = nullptr;

    /// The first wait of a head kept for a would-block and the longest, in seconds; doubled from one to the other.
    static constexpr ev_tstamp first_wait = 0.001, longest_wait = 0.050;
    /// The doublings that count: 1 ms doubled six times passes the longest wait.
    static constexpr unsigned doublings = 6;

    /// Arms the next try of the head: its wait doubled for each try it has had.
    void
    arm_later() noexcept {
        auto           &tries = write_pass_access::head_tries(_component);
        const ev_tstamp wait  = first_wait * static_cast<ev_tstamp>(1u << tries);
        if (tries < doublings)
            ++tries;
        _later = true;
        this->_async_event.start(wait < longest_wait ? wait : longest_wait);
    }

public:
    write_pass(Component &component, event::io &watcher)
        : with_timeout<write_pass>(qb::duration::zero()) // not armed: ask() and ask_later() arm it
        , _component(component)
        , _watcher(watcher) {}

    void
    ask() noexcept override {
        if (this->_async_event.is_active()) {
            if (!_later)
                return;
            this->_async_event.stop(); // a later try was waiting: what is asked now comes first, and tries that head
        }
        _later = false;
        this->_async_event.start(0.);
    }

    void
    ask_later() noexcept override {
        if (this->_async_event.is_active()) {
            // A pass is asked for the next iteration already, and tries the head first; or this head's own later
            // try is under way, whose time stands -- a try another dispatch made brings it neither closer nor
            // further.
            if (!_later || write_pass_access::head_tries(_component) != 0)
                return;
            this->_async_event.stop(); // the try of a head that has left since: this head's waits begin
        }
        arm_later();
    }

    void
    ask_holding(bool (*const reads_again)(void *) noexcept, void *const reader) noexcept override {
        _reads_again = reads_again;
        _reader      = reader;
        ask();
    }

    void
    withdraw() noexcept override {
        this->_async_event.stop();
        _later                                    = false;
        _reads_again                              = nullptr; // a stopped object watches nothing: `start()` watches again
        write_pass_access::head_tries(_component) = 0;       // what the object asks once started again begins anew
    }

    void
    on(event::timer const &) noexcept {
        const bool later       = _later;
        const auto reads_again = _reads_again;
        _later                 = false;
        _reads_again           = nullptr;
        if (!_watcher.is_active())
            return;
        if (reads_again) {
            // The reads first, given back here and by nothing else. Then the pass: for what is queued, or -- the
            // reads given back with nothing queued, a handler having written what the pass left -- for the drain to
            // be told, as the writability 3.3.0 watched told it. Nothing is fed when a pass served meanwhile gave
            // the reads back and emptied the queue: it told its drain itself.
            if (reads_again(_reader) || write_pass_access::queued(_component) != 0)
                _watcher.feed_event(EV_WRITE);
            return;
        }
        if (!write_pass_access::head_writes_on(_component))
            return;
        if (later && !write_pass_access::kept_head_may_leave(_component))
            arm_later(); // still refused whatever its destination: no write, and the next try
        else
            _watcher.feed_event(EV_WRITE);
    }
};

/// A write pass of `component` asked of the loop its io `watcher` runs on (`write_pass`): at its next iteration, or
/// `later` -- for a head a pass kept for a would-block --, or at its next iteration HOLDING the reads of `reader`
/// until then (`reads_again`: `write_pass::ask_holding()`). Nothing for a watcher that is not started -- an object
/// that is stopped, has ended or never opened its transport asks nothing of its loop, and `start()` asks for what is
/// queued (the request was made and armed, for a fire that fed nothing) --, nothing once the thread's loop is gone,
/// and nothing when the request cannot be made: the head then waits for a writability, or for the object's next
/// read, as it did before.
/// @return Whether the pass is asked: a caller that would hold its reads for it holds nothing otherwise.
template <typename Component>
QB_NOINLINE QB_COLD bool
ask_write_pass(Component &component, event::io &watcher, bool const later = false, bool (*const reads_again)(void *) noexcept = nullptr,
               void *const reader = nullptr) noexcept {
    if (thread_loop_gone() || !watcher.is_active()) [[unlikely]]
        return false;
    auto &request = write_pass_access::of(component);
    if (!request) {
        using request_t = typename std::remove_reference_t<decltype(request)>::element_type;
        try {
            request = std::make_unique<write_pass<Component, request_t>>(component, watcher);
        } catch (...) {
            return false;
        }
    }
    if (reads_again)
        request->ask_holding(reads_again, reader);
    else if (later)
        request->ask_later();
    else
        request->ask();
    return true;
}

/// What `ask_write_pass()` asked is dropped: the object stops or ends, and leaves nothing on its loop.
template <typename Component>
QB_NOINLINE QB_COLD void
withdraw_write_pass(Component &component) noexcept {
    if (auto &request = write_pass_access::of(component))
        request->withdraw();
}

/// The most datagrams one write pass of a datagram object writes: its first, then what `write_on()` writes after it.
inline constexpr int datagrams_a_pass = 64;

/// What a `write()` answers, as a number: under 0 for an error, the octets written otherwise. A class may answer with a
/// type of its own, of which 3.3.0 used these two operations; a narrower type, `bool`, is an `int` here, for what a later
/// write of the same pass answers takes its place.
template <typename Answer>
[[nodiscard]] QB_GNU_ALWAYS_INLINE constexpr auto
octets_written(Answer &&answer) noexcept(std::is_arithmetic_v<std::remove_cvref_t<Answer>> || std::is_enum_v<std::remove_cvref_t<Answer>>
                                         || (noexcept(static_cast<bool>(answer < 0)) && noexcept(static_cast<std::size_t>(answer)))) {
    if constexpr (std::is_arithmetic_v<std::remove_cvref_t<Answer>> || std::is_enum_v<std::remove_cvref_t<Answer>>)
        return +answer;
    else
        return static_cast<bool>(answer < 0) ? std::ptrdiff_t{-1} : static_cast<std::ptrdiff_t>(static_cast<std::size_t>(answer));
}

template <typename Object>
QB_GNU_ALWAYS_INLINE auto &
component_for_write(Object &object) noexcept {
    return asked<operation::write>(object);
}

/**
 * @brief What a write pass of a datagram object writes after its first datagram: the datagrams queued behind it, in
 *        the same pass, whatever their destinations (Huly QB-1284). A pass wrote ONE datagram to an IP destination:
 *        a handler that answers in two statements queues two, so with a request waiting at every pass the queue grew
 *        by a datagram a request, every answer later than the one before, up to `max_write_buffer_size()`, where the
 *        object ends for every peer (3.3.0 the same for two `publish_to()`; its two statements were one datagram).
 * @details `written` is the pass's first write's answer, counted here into `bytes` with every one after it but the
 *          last, whose answer is returned for the caller's own handling: a datagram written, nothing left, a
 *          would-block kept, an error. `datagrams_a_pass` at most, so that the loop's other watchers are served
 *          between two passes; what a pass leaves on that budget is written before the object reads again (its
 *          caller's: `io<>::write_before_the_next_read()`), so the queue of an object that answers every request
 *          stays under what ONE request queues. A head named to an AF_UNIX destination has the next pass asked of the
 *          loop here: Linux reports such a socket writable only under a quarter of its send buffer charged -- what
 *          its peers have not read stays charged to it --, while its sends succeed up to the whole, and a writability
 *          that a peer that does not read withholds never comes. A pass that ends on a head kept for a would-block
 *          leaves it to its caller, which asks for a later try. `to_the_end`: an object that is ending has no later
 *          pass -- its queue is written whole, past the budget, up to the socket's own refusal (a stream's last write
 *          is one send of its whole queue). A `write()` that TAKES NOTHING -- one of a component's own that answers 0
 *          and leaves the queue as it stood -- ends the pass where it is met, and `took_nothing` says so: that queue
 *          is not one a budget left, and nothing may wait behind it. `queued_before`, the queue's length before the
 *          pass's first write, tells it of that first write -- no second call: one a pass, as 3.3.0 made --; a caller
 *          that does not know it (the default) has the call made twice at most. As `noexcept` as the component's
 *          `write()`: one that throws is its caller's to contain, from the pass's second datagram as from its first.
 *          The two calls it makes with the component to function templates of this namespace are QUALIFIED: written
 *          bare, the name is also looked up in the namespaces and classes of the component's template arguments,
 *          which completes them, and a program whose class is built over an argument it only names is refused here.
 */
template <typename Base, typename Component>
QB_NOINLINE int
write_on(Component &component, event::io &watcher, int written, std::size_t &bytes, bool const to_the_end = false,
         bool *const       took_nothing  = nullptr,
         std::size_t const queued_before = static_cast<std::size_t>(-1)) noexcept(noexcept(class_operations::write<Base>(component))) {
    auto queued  = write_pass_access::queued(component);
    bool nothing = queued >= queued_before; // the first write left the queue as it stood
    for (int left = datagrams_a_pass - 1; !nothing && written >= 0 && queued != 0 && (left > 0 || to_the_end); --left) {
        bytes += static_cast<std::size_t>(written);
        written = static_cast<int>(class_operations::write<Base>(component));
        if (written == qb::io::ErrDatagramDropped)
            written = 0;
        const auto now = write_pass_access::queued(component);
        if (now >= queued) { // the queue no shorter: a head kept for a refusal, or a `write()` that took nothing
            nothing = written >= 0;
            break;
        }
        queued = now;
    }
    if (took_nothing)
        *took_nothing = nothing;
    if constexpr (asks_write_passes<Component>) {
        if (written >= 0 && write_pass_access::head_writes_on(component))
            detail::ask_write_pass(component, watcher);
    } else
        static_cast<void>(watcher);
    return written;
}
} // namespace detail

/**
 * @class Timeout
 * @ingroup Async
 * @brief Utility class to execute a function after a specified timeout using the event loop.
 *
 * This class inherits from `with_timeout` to schedule a one-shot execution of a
 * provided callable (function, lambda, functor). It automatically manages its own lifetime,
 * deleting itself after the function is executed or if the timeout is explicitly cancelled.
 *
 * **Allocation strategy:** every `Timeout<F>` instantiation
 * keeps a thread-local LIFO freelist so that successive `async::callback()`
 * invocations reuse the same storage. Combined with the `RegisteredKernelEvent`
 * slab, a steady-state `callback()` burns exactly zero
 * `malloc`/`free` calls.
 *
 * @tparam _Func The function type (or callable object type) to execute after the timeout -- a VALUE
 *               type: the timer owns its callable (`async::callback` instantiates it decayed).
 */
template <typename _Func>
class Timeout : public with_timeout<Timeout<_Func>> {
    static_assert(!std::is_reference_v<_Func>,
                  "Timeout owns its callable: instantiate it with the decayed type (async::callback does), never a "
                  "reference -- a reference member would outlive the caller's object it points to");

    _Func _func; /**< The callable (function, lambda, functor) to execute upon timeout. */
    bool  _delete_only = false;

    // ---- Thread-local freelist ---------------------------------------------
    // `Timeout<_Func>` is self-deleting (`delete this` on fire), so we can
    // safely intercept `operator new` / `operator delete` on a per-
    // instantiation basis. The listener is thread-local and all
    // `async::callback` traffic flows through it, so this pool sees zero
    // contention.
    //
    // Thread-exit draining (mirrors detail::CoroutineFrameAllocator): the pool
    // is a thread_local RAII holder whose destructor frees every parked block at
    // thread termination. The main thread keeps its pool reachable until process
    // exit, but a *joined worker* thread abandons its TLS — without draining, a
    // Timeout freed there at exit (notably one the listener reclaims from
    // `~listener` when its one-shot never fired) is lost and reported as a leak.
    // A separate `_pool_alive()` guard (a trivially destructible bool that
    // outlives the holder in TLS-teardown order) lets a `delete` that runs after
    // the holder was destroyed — exactly the `~listener` reclamation case, the
    // freelist TLS having torn down first — bypass the dead free-list and return
    // straight to the global allocator instead of re-leaking the block.
    QB_ABI_ANCHOR static bool &
    _pool_alive() noexcept {
        thread_local bool alive = false;
        return alive;
    }

    struct FreeList {
        void *head = nullptr;
        FreeList() noexcept {
            _pool_alive() = true;
        }
        ~FreeList() noexcept {
            _pool_alive() = false;
            void *p       = head;
            while (p) {
                void *next = *static_cast<void **>(p);
                ::operator delete(p, std::align_val_t{alignof(Timeout)}); // UNSIZED: sized+aligned needs __cpp_sized_deallocation
                p = next;
            }
            head = nullptr;
        }
    };

    QB_ABI_ANCHOR static FreeList &
    _freelist() noexcept {
        thread_local FreeList fl;
        return fl;
    }

public:
    static void *
    operator new(std::size_t sz) {
        // `operator new` is only reached from a running event loop (an
        // `async::callback`), never during teardown, so the pool is always in
        // its alive window here — touching `_freelist()` also (re)constructs the
        // holder and arms `_pool_alive()`.
        auto &fl = _freelist();
        if (fl.head) {
            void *p = fl.head;
            fl.head = *static_cast<void **>(p);
            return p;
        }
        // Honour the type's alignment: `_func` may capture a by-value event
        // (cache-line aligned). Plain ::operator new only guarantees 16 B,
        // under-aligning the closure → SIGSEGV on the aligned AVX moves the
        // optimiser emits for the event copy under -march=native.
        return ::operator new(sz, std::align_val_t{alignof(Timeout)});
    }

    static void
    operator delete(void *p) noexcept {
        if (!p)
            return;
        // A delete that runs after this thread's pool was torn down (the
        // listener reclaiming a still-pending Timeout from `~listener`, the
        // freelist TLS having destructed first) must not chain onto the dead
        // free-list — return the block to the global allocator instead.
        if (!_pool_alive()) {
            ::operator delete(p, std::align_val_t{alignof(Timeout)});
            return;
        }
        auto &fl                 = _freelist();
        *static_cast<void **>(p) = fl.head;
        fl.head                  = p;
    }

    // C++14 sized-delete forward.
    static void
    operator delete(void *p, std::size_t) noexcept {
        Timeout::operator delete(p);
    }

    /**
     * @brief Constructor that schedules a function to be called after a timeout.
     * @param func The function to execute: copied into the Timeout from an lvalue, moved from an rvalue.
     * @param timeout Timeout duration in seconds before execution. If `0.0` or less,
     *                the function is executed immediately (or in the next loop iteration,
     *                depending on `with_timeout` behavior) and this `Timeout` object is deleted.
     */
    template <typename F>
    requires std::is_constructible_v<_Func, F &&>
    Timeout(F &&func, qb::duration timeout)
        : with_timeout<Timeout<_Func>>(timeout > qb::duration::zero() ? timeout : qb::duration::zero())
        , _func(std::forward<F>(func)) {
        // Register as a loop-owned object: this Timeout self-`delete`s only when its
        // one-shot timer fires, so a listener teardown (`clear()`) before that fire
        // would otherwise orphan it. The deleter lets `clear()` reclaim it instead.
        this->_async_event._interface->set_owner(this, [](void *p) noexcept { delete static_cast<Timeout *>(p); });
        if (timeout <= qb::duration::zero()) {
            try {
                _func();
            } catch (...) {
                detail::log_handler_exception("a callback", "its caller goes on"); // run inline: said, never thrown (QB-1283)
            }
            _delete_only = true;
            this->_async_event.start(0.);
        }
    }

    /**
     * @brief Timer event handler called when the timeout expires.
     * @param event The `event::timer` that triggered (marked as unused here as specific timer details are not needed).
     * @details Executes the stored function `_func` and then deletes this `Timeout` object,
     *          ensuring one-shot execution and automatic cleanup.
     */
    void
    on(event::timer const & /*event*/) {
        if (!_delete_only) {
            try {
                _func();
            } catch (...) {
                detail::log_handler_exception("a callback", "the loop goes on");
            }
        }
        delete this;
    }
};

/**
 * @brief Run a callable INLINE, right now (no scheduling).
 * @ingroup Async
 * @tparam _Func The type of the callable (function, lambda, functor).
 * @param func The callable to execute.
 *
 * @warning Despite the name, this overload does **not** defer: it simply calls
 *          `func()` synchronously. It is a convenience alias for `func()`; there is
 *          no `Timeout`, no event-loop turn, no timer. If you call it from inside an
 *          event handler to "schedule work for later", the work runs immediately,
 *          re-entrantly — a classic source of use-after-free when `func` destroys the
 *          object the handler is running on.
 *
 * Pick the right primitive:
 *  - run on the **next loop turn** (after the current handler unwinds, no delay) →
 *    use `async::defer(func)`;
 *  - run after a **real timed delay** → use `callback(func, duration)` with `duration > 0`;
 *  - run **inline right now** → this overload, or just call `func()`.
 */
template <typename _Func>
void
callback(_Func &&func) {
    func();
}

/**
 * @brief Run a callable once, after `timeout`, on this thread's event loop (a self-deleting timer).
 * @ingroup Async
 * @param func The callable. The timer keeps its OWN copy -- copied from an lvalue, moved from an
 *             rvalue -- so nothing of the caller's object is referenced once `callback` returns.
 * @param timeout The delay; a non-positive one runs `func` inline, before `callback` returns.
 * @details Bound to no actor: a closure that captures `this` of an actor fires after `~Actor()`.
 *          Inside an actor, wait with `spawn` + `co_await ctx.sleep(d)`, or keep a `scoped_callback`
 *          handle as a member (destroying it cancels).
 */
template <typename _Func, typename Rep, typename Period>
void
callback(_Func &&func, std::chrono::duration<Rep, Period> timeout) {
    using Fn = std::decay_t<_Func>;
    static_assert(std::is_constructible_v<Fn, _Func &&>,
                  "qb::io::async::callback: the timer keeps its own copy of the callable -- an lvalue must be "
                  "copy-constructible; std::move a move-only callable in");
    const qb::duration d = std::chrono::duration_cast<qb::duration>(timeout);
    if (d <= qb::duration::zero()) {
        func();
        return;
    }
    // libev caches the monotonic "now" at the start of each loop iteration, and a core that has
    // nothing to fire no longer runs the loop at all (Huly QB-190), so that cache can be
    // arbitrarily stale here -- a timer armed against it would expire early, at once in the
    // worst case. `event::timer::start` (which `with_timeout`'s constructor calls) refreshes the
    // loop's clock before arming, so the requested delay is honoured whatever the owning thread
    // did since the loop last ran.
    new Timeout<Fn>(std::forward<_Func>(func), d);
}

/**
 * @class ScopedTimeout
 * @ingroup Async
 * @brief RAII one-shot timer whose lifetime is owned by the caller.
 *
 * Unlike `Timeout<_Func>` (which `delete`s itself after firing), `ScopedTimeout`
 * is owned by the caller via `std::unique_ptr` (or direct stack placement as a
 * member variable). This avoids the heap allocation + self-delete dance on hot
 * paths where the caller already keeps the timer handle around (retry loops,
 * watchdogs, per-connection deadlines, …) and makes cancellation trivial:
 * destroying the object stops the watcher and releases its registration.
 *
 * If `timeout <= 0`, the callback is executed inline at construction time (to
 * match `callback()`'s "fire immediately" semantics).
 *
 * @tparam _Func Callable invoked when the timer expires.
 */
template <typename _Func>
class ScopedTimeout : public with_timeout<ScopedTimeout<_Func>> {
    static_assert(!std::is_reference_v<_Func>, "ScopedTimeout owns its callable: instantiate it with the decayed type (scoped_callback does)");

    _Func _func;
    bool  _fired = false;

public:
    /// @param func The callable: copied from an lvalue, moved from an rvalue.
    template <typename F>
    requires std::is_constructible_v<_Func, F &&>
    ScopedTimeout(F &&func, qb::duration timeout)
        : with_timeout<ScopedTimeout<_Func>>(timeout > qb::duration::zero() ? timeout : qb::duration::zero())
        , _func(std::forward<F>(func)) {
        if (timeout <= qb::duration::zero()) {
            _fired = true;
            try {
                _func();
            } catch (...) {
                detail::log_handler_exception("a callback", "its caller goes on"); // run inline, in the caller's frame
            }
        }
    }

    /** @brief Whether the scheduled callback has already executed. */
    [[nodiscard]] bool
    fired() const noexcept {
        return _fired;
    }

    /** @brief Cancel the scheduled callback if it has not fired yet. */
    void
    cancel() noexcept {
        this->setTimeout(qb::duration::zero());
    }

    /**
     * @brief Internal libev timer callback. Users should not call this directly.
     * @private
     */
    void
    on(event::timer const & /*event*/) {
        if (_fired)
            return;
        _fired = true;
        try {
            _func();
        } catch (...) {
            detail::log_handler_exception("a callback", "the loop goes on");
        }
    }
};

/**
 * @brief Create an owned one-shot timer without relying on the self-deleting
 *        `Timeout<_Func>` pattern used by `callback()`.
 * @ingroup Async
 *
 * @tparam _Func Callable invoked when the timer expires.
 * @param  func  The callable to execute: the timer keeps its own copy (copied from an lvalue,
 *               moved from an rvalue).
 * @param  timeout Timer duration in seconds (0 or less → fires immediately).
 * @return `std::unique_ptr<ScopedTimeout<std::decay_t<_Func>>>` owning the timer.
 *
 * Prefer this over `async::callback()` on hot paths: destroying (or reusing) the
 * returned pointer cancels the pending callback without touching the heap twice.
 */
template <typename _Func>
[[nodiscard]] auto
scoped_callback(_Func &&func) {
    using Timer = ScopedTimeout<std::decay_t<_Func>>;
    static_assert(std::is_constructible_v<std::decay_t<_Func>, _Func &&>,
                  "qb::io::async::scoped_callback: the timer keeps its own copy of the callable -- an lvalue must be "
                  "copy-constructible; std::move a move-only callable in");
    return std::make_unique<Timer>(std::forward<_Func>(func), qb::duration::zero());
}

/**
 * @brief `std::chrono` / `qb::duration` overload of `scoped_callback`.
 * @ingroup Async
 */
template <typename _Func, typename Rep, typename Period>
[[nodiscard]] auto
scoped_callback(_Func &&func, std::chrono::duration<Rep, Period> timeout) {
    using Timer = ScopedTimeout<std::decay_t<_Func>>;
    static_assert(std::is_constructible_v<std::decay_t<_Func>, _Func &&>,
                  "qb::io::async::scoped_callback: the timer keeps its own copy of the callable -- an lvalue must be "
                  "copy-constructible; std::move a move-only callable in");
    return std::make_unique<Timer>(std::forward<_Func>(func), std::chrono::duration_cast<qb::duration>(timeout));
}

/**
 * @class file_watcher
 * @ingroup FileSystem
 * @brief CRTP base class for watching a single file for attribute changes and processing its contents.
 *
 * This template class uses an `event::file` (which wraps `ev::stat`) to monitor
 * a specified file path for changes in its attributes (e.g., size, modification time).
 * When changes are detected, it can read the file content and process it using a `AProtocol`.
 *
 * @tparam _Derived The derived class type (CRTP pattern) that implements transport-specific
 *                  read operations and handles protocol messages and file events.
 */
template <typename _Derived>
class file_watcher : public base<file_watcher<_Derived>, event::file> {
    QB_ASKS_THE_CLASS
    friend std::type_identity<file_watcher>
    qb_part_found(qb::detail::part_tag<file_watcher>, const volatile void *) {
        return {};
    }
    using base_t                    = base<file_watcher<_Derived>, event::file>;
    IProtocol            *_protocol = no_protocol(); /**< Active protocol; the NoProtocol sentinel (never null) until switch_protocol(). */
    detail::protocol_list _protocol_list;            /**< Owned protocols: they end with the watcher, one at a time. */
    std::size_t           _max_message_size = QB_MAX_MESSAGE_SIZE; /**< Maximum allowed message size. */

public:
    using base_io_t                     = file_watcher<_Derived>; /**< Base I/O type alias for CRTP. */
    constexpr static const bool do_read = true;                   /**< Flag indicating this watcher type reads file content. */

    /**
     * @brief Default constructor.
     * Initializes the file_watcher without a specific protocol.
     * A protocol can be set later using `switch_protocol`.
     */
    file_watcher() = default;

    /**
     * @brief Constructor with an initial protocol instance.
     * @param protocol Pointer to an existing protocol instance. The watcher takes
     *                 ownership and will delete it on destruction — the same
     *                 contract as `input(IProtocol*)` / `io(IProtocol*)` (the
     *                 previous non-owning behavior here was the lone exception
     *                 and leaked the instance unless callers tracked it manually).
     */
    file_watcher(IProtocol *protocol)
        : _protocol(protocol ? protocol : no_protocol()) { // keep the never-null invariant
        if (protocol)
            _protocol_list.push_back(std::unique_ptr<IProtocol>(protocol));
    }

    /**
     * @brief Deleted copy constructor to prevent unintended copying of watcher state and resources.
     */
    file_watcher(file_watcher const &) = delete;

    /**
     * @brief Destructor.
     * @details Cleans up all protocol instances created and owned by this `file_watcher`
     *          (i.e., those added to `_protocol_list` via `switch_protocol`).
     */
    ~file_watcher() noexcept = default;

    /**
     * @brief Switches to a new protocol for processing file contents, taking ownership.
     * @tparam _Protocol The concrete `AProtocol` type to instantiate.
     * @tparam _Args Argument types for the `_Protocol` constructor.
     * @param args Arguments to forward to the `_Protocol` constructor.
     * @return Pointer to the newly created and activated protocol instance if successful (protocol's `ok()` returns true),
     *         otherwise `nullptr` (and the created protocol is deleted).
     * @details Any previously owned protocol is not deleted by this method. The new protocol instance
     *          is added to an internal list and will be cleaned up by the `file_watcher` destructor.
     *          The current active protocol is set to this new instance.
     *
     * @note **Error Handling:** If the protocol constructor throws an exception, it will propagate to the caller.
     *       If `ok()` returns false, the protocol is immediately deleted and `nullptr` is returned.
     *
     * @note **Memory Management:** The protocol instance is owned by this component and will be deleted when
     *       the component is destroyed.
     */
    template <typename _Protocol, typename... _Args>
    _Protocol *
    switch_protocol(_Args &&...args) {
        auto up = std::make_unique<_Protocol>(std::forward<_Args>(args)...);
        if (up->ok()) {
            auto *raw = up.get();
            _protocol_list.push_back(std::move(up));
            _protocol = raw;
            return raw;
        }
        return nullptr;
    }

    /**
     * @brief Starts watching a file for attribute changes.
     * @param fpath Path to the file to watch.
     * @param interval How often the path is stat()ed where it is POLLED: macOS, Windows, and a Linux filesystem libev
     *           does not know to be local (on a local one inotify wakes the watcher and this is unused). Floor ~0.107 s.
     * @details Initializes and starts the underlying `ev::stat` watcher for the specified file.
     *          The `on(event::file&)` handler will be called when changes are detected.
     *          A path the system cannot be told is not watched. On Windows the C library reads the watched name in the
     *          process's ANSI code page: one that page lacks is refused (since 3.4; before, it ended the process).
     *          Whether the path is watched is asked of the watcher, which this class gives to those that derive from it:
     *          `_async_event.is_active()`. Where it is not, `errno` says why: `EILSEQ` for such a name, `ENOMEM`. Read it
     *          after that refusal alone: a start that watches never clears it, and may leave there what the file's own
     *          `stat()` answered, `ENOENT` for one that does not exist yet.
     */
    void
    start(const std::filesystem::path &fpath, qb::duration interval = std::chrono::milliseconds(100)) noexcept {
        // ev_stat keeps the path POINTER (it does not copy — see ev++.h), so the watcher
        // must own the narrow path string for as long as it is active.
        const auto refused = qb::detail::path_octets(fpath, qb::detail::path_reader::watcher, _watched_path);
        if (refused != std::errc{}) {
            this->_async_event.stop(); // the path it held is gone
            QB_LOG_WARN("[qb-io] a path that the system cannot be told is not watched: error " << static_cast<int>(refused));
            errno = static_cast<int>(refused); // after the log, which may set it
            return;
        }
        this->_async_event.start(_watched_path.c_str(), qb::detail::to_ev_seconds(interval));
    }

    /**
     * @brief Stops watching the file.
     * @details Stops the underlying `ev::stat` watcher. No more file events will be generated for this path.
     *          The associated file descriptor in the transport is typically not closed by this call alone.
     */
    void
    disconnect() noexcept {
        this->_async_event.stop();
    }

    /**
     * @brief Reads all available data from the file and processes it using the current protocol.
     * @return `0` on success (all data read and processed, or file unchanged and no data to read) -- a message whose
     *         handler threw included: it is skipped (below).
     *         `-1` if the protocol becomes invalid, or if `_Derived::read()` fails or is refused: the buffer holds its cap, nothing framed.
     * @details This method is typically called from the `on(event::file&)` handler when a change
     *          is detected (e.g. file size increased). It repeatedly calls `_Derived::read()` to fill the input buffer,
     *          then processes messages via `_protocol->getMessageSize()` and `_protocol->onMessage()`.
     *          It also invokes `_Derived::eof()` and potentially `_Derived::on(event::pending_read&&)`
     *          or `_Derived::on(event::eof&&)` based on the read outcome and buffer state.
     *
     * @note **A handler that throws** (Huly QB-1283). A watcher reads ONE file that other programs write -- a log it
     *       tails -- so it goes on, as a datagram object does: the message whose `on(message)` threw is skipped (logged
     *       with its `what()`, consumed, the protocol reset to the next message's start) and the read goes on; an
     *       `on(event::pending_read&&)` or `on(event::eof&&)` that throws is logged and the read goes on. Under the
     *       process-wide `noexcept` of the protocols' `onMessage()`, the throw terminated the process.
     *
     * @note **Error Handling:** If this method returns `-1`, the `on(event::file&)` handler will stop
     *       the watcher and close the file. The error is not propagated via an event, but the watcher
     *       will stop monitoring the file. If you need error notification, implement `on(event::file&)`
     *       in your derived class to handle the case where `read_all()` fails.
     *
     * @note Requires the component's `do_read` to be true (which it is for `file_watcher` by default).
     *       Assumes `_protocol` is not null if messages are expected.
     *
     * @note **Protocol Validation:** If `_protocol` is null or becomes invalid during processing,
     *       the method returns `-1` immediately. This ensures that invalid protocol states are
     *       detected and handled appropriately.
     */
    int
    read_all() {
        constexpr const auto invalid_ret = static_cast<std::size_t>(-1);
        std::size_t          ret         = 0u;
        do {
            ret = static_cast<std::size_t>(detail::asked<detail::operation::read>(Derived).read());
            if (unlikely(ret == invalid_ret || ret == static_cast<std::size_t>(-2))) // -2: refused, the buffer holds its cap
                return -1;
            // Stop if the protocol is invalid — or absent: a cleared/unset protocol is the
            // NoProtocol sentinel whose ok() is false (so no separate null check is needed).
            if (unlikely(!this->_protocol->ok()))
                return -1;
            // Use a separate variable for the framing loop: reusing `ret` here
            // (previous code) left it at 0 after the inner loop, so the outer
            // do/while never iterated and only one read() chunk was processed
            // per file event — files larger than one read buffer stalled.
            std::size_t msg_size = 0u;
            while ((msg_size = this->_protocol->getMessageSize()) > 0) {
                if (unlikely(msg_size > _max_message_size)) {
                    this->_protocol->not_ok();
                    return -1;
                }
                // What the handler throws -- through its protocol -- skips that message and the read goes on (Huly
                // QB-1283): the message is consumed below like any other, and the protocol, which the handler left
                // part-way through it, starts again at the next one.
                try {
                    this->_protocol->onMessage(msg_size);
                } catch (...) {
                    detail::log_handler_exception("a file watcher's on(message)", "the message is skipped, the read goes on");
                    this->_protocol->reset();
                }
                if (unlikely(!this->_protocol->ok()))
                    return -1;
                detail::asked<detail::operation::flush>(Derived).flush(msg_size);
            }
            // A framer that rejected the bytes invalidated itself and answered 0: report it now, not on
            // a next file event that may never come (Huly QB-293).
            if (unlikely(!this->_protocol->ok()))
                return -1;
            detail::asked<detail::operation::eof>(Derived).eof();
            if constexpr (qb::has_on<_Derived, event::pending_read> || qb::has_on<_Derived, event::eof>) {
                try {
                    const auto pendingRead = detail::asked<detail::operation::pending_read>(Derived).pendingRead();
                    if (pendingRead) {
                        if constexpr (qb::has_on<_Derived, event::pending_read>) {
                            auto evt__pending_read = event::pending_read{pendingRead};
                            Derived.on(std::move(evt__pending_read));
                        }
                    } else {
                        if constexpr (qb::has_on<_Derived, event::eof>) {
                            auto evt__eof = event::eof{};
                            Derived.on(std::move(evt__eof));
                        }
                    }
                } catch (...) {
                    detail::log_handler_exception("a file watcher's on(pending_read) or on(eof)", "the read goes on");
                }
            }
        } while (ret);
        return 0;
    }

private:
    friend class listener::RegisteredKernelEvent<event::file, file_watcher>;

    std::string _watched_path; /**< Owns the narrow path string for ev_stat's lifetime (ev_stat does not copy it). */

    /**
     * @brief Internal file event handler, called by the listener when `event::file` (for the watched file) triggers.
     * @param event The `event::file` containing current (`event.attr`) and previous (`event.prev`) `stat` data.
     * @details
     * This handler is invoked by the event loop when libev detects a change in the watched file's attributes.
     * It performs several checks:
     *  - Forwards the raw `event::file` to `_Derived::on(event::file&)` if the derived class implements it.
     *  - Checks if the file link count (`event.attr.st_nlink`) is zero, indicating deletion, and if so, stops watching and closes.
     *  - Checks if the protocol is valid (`_protocol->ok()`).
     *  - If the component's `do_read` is true and the file size has increased (`diff_read > 0`), it calls `read_all()`.
     *  - If any critical error occurs (e.g., `lseek` fails after size decrease, `read_all()` returns < 0), it stops the watcher and closes.
     *
     * The raw `on(event::file&)` that throws is contained here, not at the listener (Huly QB-1283): unwound there, it
     * skipped this event's read, and what was appended stayed unread until another change. Logged with its `what()`,
     * and the read goes on.
     */
    void
    on(event::file const &event) { // handler-access: the listener's watcher callback, not a gated dispatch
        qb_reads_what_it_counts<_Derived>();
        int ret = 0;

        // forward event to Derived if desired
        if constexpr (qb::has_on<_Derived, event::file>) {
            try {
                Derived.on(event);
            } catch (...) {
                detail::log_handler_exception("a file watcher's on(event::file)", "the read goes on");
            }
        }

        auto diff_read = event.attr.st_size - event.prev.st_size;
        if (!_protocol->ok() || !event.attr.st_nlink
            || (diff_read < 0 && lseek(detail::component_of(Derived).transport().native_handle(), 0, SEEK_SET)))
            ret = -1;
        else if (diff_read) {
            if constexpr (detail::asked_t<detail::operation::do_read, _Derived>::do_read) {
                ret = read_all();
            }
        }

        if (ret < 0) {
            this->_async_event.stop();
            detail::asked<detail::operation::close>(Derived).close();
        }
    }
};

/**
 * @class directory_watcher
 * @ingroup FileSystem
 * @brief CRTP base class for watching a directory for attribute changes.
 *
 * This template class uses an `event::file` (wrapping `ev::stat`) to monitor
 * a specified directory path for changes in its attributes. Unlike `file_watcher`,
 * it generally does not read directory contents itself but notifies the derived class of changes.
 *
 * @tparam _Derived The derived class type (CRTP pattern) that handles the `on(event::file&)` notification.
 */
template <typename _Derived>
class directory_watcher : public base<directory_watcher<_Derived>, event::file> {
    friend std::type_identity<directory_watcher>
    qb_part_found(qb::detail::part_tag<directory_watcher>, const volatile void *) {
        return {};
    }
    using base_t = base<directory_watcher<_Derived>, event::file>;

public:
    using base_io_t                     = directory_watcher<_Derived>; /**< Base I/O type alias for CRTP. */
    constexpr static const bool do_read = false; /**< Flag indicating this watcher type does not read directory content directly. */

    /**
     * @brief Default constructor.
     */
    directory_watcher() = default;

    /**
     * @brief Destructor.
     */
    ~directory_watcher() = default;

    /**
     * @brief Starts watching a directory for attribute changes.
     * @param fpath Path to the directory to watch.
     * @param interval How often the path is stat()ed where it is polled -- see `file_watcher::start`. Default 100 ms.
     * @details Initializes and starts the underlying `ev::stat` watcher for the specified directory path.
     *          The `on(event::file&)` handler will be called when changes to the directory's attributes are detected.
     *          A path the system cannot be told is not watched, and `_async_event.is_active()` then answers false:
     *          `file_watcher::start()` says why, and when `errno` may be read.
     */
    void
    start(const std::filesystem::path &fpath, qb::duration interval = std::chrono::milliseconds(100)) noexcept {
        // ev_stat keeps the path POINTER (it does not copy — see ev++.h), so the watcher
        // must own the narrow path string for as long as it is active.
        const auto refused = qb::detail::path_octets(fpath, qb::detail::path_reader::watcher, _watched_path);
        if (refused != std::errc{}) {
            this->_async_event.stop(); // the path it held is gone
            QB_LOG_WARN("[qb-io] a path that the system cannot be told is not watched: error " << static_cast<int>(refused));
            errno = static_cast<int>(refused); // after the log, which may set it
            return;
        }
        this->_async_event.start(_watched_path.c_str(), qb::detail::to_ev_seconds(interval));
    }

    /**
     * @brief Stops watching the directory.
     * @details Stops the underlying `ev::stat` watcher. No more file events for this directory will be generated.
     */
    void
    disconnect() noexcept {
        this->_async_event.stop();
    }

private:
    friend class listener::RegisteredKernelEvent<event::file, directory_watcher>;

    std::string _watched_path; /**< Owns the narrow path string for ev_stat's lifetime (ev_stat does not copy it). */

    /**
     * @brief Internal directory event handler, called by the listener when `event::file` (for the directory) triggers.
     * @param event The `event::file` containing current and previous `stat` data for the directory.
     * @details This method primarily forwards the `event::file` to the `_Derived::on(event::file&)`
     *          handler if the derived class has implemented it. It does not attempt to read directory contents itself,
     *          as the component's `do_read` is false for `directory_watcher`.
     *          Any further action based on directory attribute changes is the responsibility of the derived class.
     */
    void
    on(event::file const &event) { // handler-access: the listener's watcher callback, not a gated dispatch
        // forward event to Derived if desired
        if constexpr (qb::has_on<_Derived, event::file>) {
            Derived.on(event);
        }
    }
};

/**
 * @class input
 * @ingroup Async
 * @brief CRTP base class for managing asynchronous input operations with protocol processing.
 *
 * This template class provides functionality for asynchronous input. It uses an `event::io`
 * watcher to monitor a file descriptor for read readiness. Data read from the transport
 * (provided by the component's `transport()`) is processed using an `AProtocol` instance.
 *
 * @note **Thread Safety:** This class and all its derived instances are designed for
 *       single-threaded use within a VirtualCore. All methods, including event handlers,
 *       are called sequentially in the same thread. No synchronization is required for
 *       internal state (`_protocol`, `_on_message`, `_is_disposed`, etc.) as long as
 *       the object is not shared between threads.
 *
 * @tparam _Derived The derived class type (CRTP pattern) that provides the transport
 *                  (e.g., a socket wrapper) and handles protocol messages and I/O events.
 */
template <typename _Derived>
class input : public base<input<_Derived>, event::io> {
    friend struct detail::server_end_access; // a registry that ends tells the sessions somebody else still owns
    /// Whether what the protocol leaves of a read is dropped with its partial state: as `io<>`'s.
    template <typename T>
    [[nodiscard]] static constexpr bool
    qb_drops_incomplete_frames() noexcept {
        if constexpr (requires { typename std::bool_constant<static_cast<bool>(T::has_reset_on_pending_read)>; })
            return static_cast<bool>(T::has_reset_on_pending_read);
        else
            return detail::resets_input_per_read<T>;
    }
    friend std::type_identity<input>
    qb_part_found(qb::detail::part_tag<input>, const volatile void *) {
        return {};
    }
    using base_t                    = base<input<_Derived>, event::io>;
    IProtocol            *_protocol = no_protocol(); /**< Active protocol; the NoProtocol sentinel (never null) until switch_protocol(). */
    detail::protocol_list _protocol_list;            /**< Owned protocols; one a dispatch cleared ends once it has returned (QB-1278). */
    bool                  _on_message  = false; /**< Internal flag to prevent re-entrant calls to `on(event::io&)` during message processing. */
    unsigned char         _is_disposed = 0;     /**< `dispose()` ran: once. `detail::ended_with_its_server`: a session's server ended. */
    std::uint8_t          _read_paused = 0;     /**< Where reading stands, a `detail::read_state` (`pause_reading()`). */
    bool                  _nonblocking = false; /**< start() made the descriptor non-blocking: its end sets no mode (Huly QB-1284). */
    int                   _reason      = 0;     /**< Stores the reason for disconnection if initiated by `disconnect()`. */
    int                   _system_error = 0;    /**< Stores the system error code (errno) if an I/O error occurred. */
    std::size_t _max_message_size       = QB_MAX_MESSAGE_SIZE; /**< Maximum allowed message size for DoS protection. Configurable at runtime. */
    std::size_t _bytes_read             = 0;                   /**< Total number of bytes read from the transport. */
    std::size_t _messages_processed     = 0;                   /**< Total number of messages successfully processed. */

public:
    using base_io_t                        = input<_Derived>; /**< Base I/O type alias for CRTP. */
    constexpr static const bool has_server = false;           /**< Indicates this component is not inherently a server (e.g., an acceptor). */

    /**
     * @brief Default constructor.
     * Initializes the input component without a specific protocol.
     * A protocol should be set using `switch_protocol()` before starting operations that require one.
     */
    input() = default;

    /**
     * @brief Constructor with an initial protocol instance.
     * @param protocol Pointer to an existing protocol instance. This `input` component will use it and
     *                 take ownership by adding it to its internal list of protocols for cleanup.
     * @note If the protocol is managed externally, consider setting it via `set_protocol_no_ownership` (if such a method existed)
     *       or ensure `clear_protocols` is not called if it would delete an externally managed protocol.
     *       Currently, this constructor implies ownership.
     */
    input(IProtocol *protocol)
        : _protocol(protocol ? protocol : no_protocol()) { // keep the never-null invariant
        if (protocol)
            _protocol_list.push_back(std::unique_ptr<IProtocol>(protocol));
    }

    /**
     * @brief Deleted copy constructor to prevent unintended copying of I/O state and resources.
     */
    input(input const &) = delete;

    /**
     * @brief Destructor.
     * @details RAII: `_protocol_list` destroys every protocol it owns, those a dispatch retired included.
     *          The base class destructor handles unregistering the `event::io` watcher.
     */
    ~input() noexcept = default;

    /**
     * @brief Switches to a new protocol for processing input, taking ownership of the new protocol.
     * @tparam _Protocol The concrete `AProtocol` type to instantiate.
     * @tparam _Args Argument types for the `_Protocol` constructor.
     * @param args Arguments to forward to the `_Protocol` constructor.
     * @return Pointer to the newly created and activated protocol instance if successful (protocol's `ok()` returns true),
     *         otherwise `nullptr` (and the created protocol instance is deleted).
     * @details The new protocol instance is added to an internal list and will be cleaned up by this `input` component's destructor.
     *          The current active protocol is set to this new instance. Previous protocols in the list are not deleted by this call.
     *
     * @note **Usage:** This method is typically called during initialization or when switching between different message formats.
     *       For example, you might switch from a handshake protocol to a main protocol after authentication.
     *
     * @note **Error Handling:** If the protocol constructor throws an exception, it will propagate to the caller.
     *       If `ok()` returns false, the protocol is immediately deleted and `nullptr` is returned.
     *
     * @note **Memory Management:** The protocol instance is owned by this component and is deleted by
     *       `clear_protocols()` -- once the dispatch has returned when called from one (QB-1278) -- or with the component.
     */
    template <typename _Protocol, typename... _Args>
    _Protocol *
    switch_protocol(_Args &&...args) {
        auto up = std::make_unique<_Protocol>(std::forward<_Args>(args)...);
        if (up->ok()) {
            auto *raw = up.get();
            _protocol_list.push_back(std::move(up));
            _protocol = raw;
            return raw;
        }
        return nullptr;
    }

    /**
     * @brief Ends every owned protocol; the NoProtocol sentinel is active once it returns, or what a destructor switched in.
     * @details One rule: a protocol is not destroyed under a pass. From the read loop's dispatch -- a protocol's
     *          `onMessage()`, the handler it calls, anything they call, a handler that has re-armed its component
     *          (`start()`, `reset_io_state()`) included -- and from under a `protocol_pass()` they end once the
     *          outermost of those has returned (Huly QB-1278). Outside any pass they are destroyed before it
     *          returns.
     */
    void
    clear_protocols() {
        _protocol = no_protocol(); // first: a destructor's switch_protocol() stays the active one; never null
        _protocol_list.clear(_on_message);
    }

    /**
     * @brief Opens a pass: until the object it returns is destroyed, `clear_protocols()` retires the protocols
     *        instead of destroying them, as it does under the read loop's dispatch (Huly QB-1278).
     * @details For code that runs a member function of this component's protocol OUTSIDE the read loop -- from
     *          `on(event::pending_read&&)` or `on(event::eof&&)`, from a timer, from a call the application makes --
     *          when application code can be reached from it: with no pass, a `clear_protocols()` made there destroys
     *          the protocol whose member function is still running. Hold the pass across that call:
     *          `const auto pass = this->protocol_pass();`. Passes nest, with each other and with the read loop's
     *          dispatch; the protocols a clear retired end when the outermost of them returns, the dispatch flag
     *          set while they end, as for any retired protocol. Nothing else changes under a pass: the component
     *          is still dispatched, and its teardown is not held. A pass is one call's scope -- an automatic object
     *          of the function that runs the protocol, never kept and never held across a coroutine's suspension:
     *          it holds a reference to its component, not a share, and retires every clear for as long as it lives.
     */
    [[nodiscard]] auto
    protocol_pass() noexcept {
        return detail::protocol_list::pass<&input::_protocol_list, &input::_on_message, input>{*this};
    }

    [[nodiscard]] IProtocol *
    protocol() noexcept {
        return _protocol; // never null; "no protocol set" is the NoProtocol sentinel → compare against no_protocol()
    }

    [[nodiscard]] IProtocol const *
    protocol() const noexcept {
        return _protocol; // never null (NoProtocol sentinel when none set)
    }

    /**
     * @brief Starts asynchronous input operations.
     * @details Sets the component's transport to non-blocking mode
     *          and starts the `event::io` watcher to listen for read events (`EV_READ`).
     *          Resets any previous disconnection reason (`_reason = 0`) and system error (`_system_error = 0`).
     *          Where the system refuses that mode nothing is read or written, and the loop's next dispatch ends the component
     *          with the error of the refusal (Huly QB-1414).
     *
     * @note **Usage:** This method should be called after setting up the transport (e.g., after `connect()` or `accept()`)
     *       and optionally setting a protocol via `switch_protocol()`. Once started, the component will automatically
     *       read data from the transport and process messages through the active protocol.
     *
     * @note **Actor Integration:** When used within a `qb::Actor`, this is typically called in `onInit()` or after
     *       establishing a connection. The component will then automatically trigger `on(event::io&)` events
     *       which are handled by the derived class's event handlers.
     *
     * @note **Example Usage:**
     * @code
     * class MyClient : public qb::Actor, public qb::io::use<MyClient>::tcp::client<> {
     * public:
     *   qb::io::async::task<bool> onInit() override {
     *     // Set up protocol before starting
     *     this->template switch_protocol<MyProtocol>(*this);
     *
     *     // Connect to server
     *     if (this->transport().connect_v4("127.0.0.1", 8080) < 0) {
     *       co_return false; // Connection failed
     *     }
     *
     *     // Start reading data
     *     this->start();
     *     co_return true;
     *   }
     *
     *   void on(MyProtocol::message &&msg) {
     *     // Handle incoming messages
     *   }
     * };
     * @endcode
     */
    void
    start() noexcept {
        // Never arm a watcher on an invalid fd: on POSIX `ev_io_start(fd<0)` writes into `anfds[-1]` (the debug assert is
        // compiled out in release → OOB, CWE-787). start() is "begin I/O on a connected transport"; if the transport is not
        // open, no-op. Gated on native_handle() (== is_open() here — sys__socket: `fd != invalid_socket`), NOT is_open(),
        // to keep the async transport surface minimal (native_handle/read/write/set_nonblocking/close).
        const auto handle = detail::component_of(Derived).transport().native_handle();
        if (unlikely(handle == qb::io::invalid_socket))
            return;
        // The reading stays where it stands: a suspension made before this start -- in a constructor, or under a
        // stop() -- holds from it (read_events()), and it ends with the connection, never with a start. So does the
        // dispatch flag: it is the read pass's own, set when it begins and cleared at each of its exits, and a
        // start() made from one of its handlers must not lower the guard under it -- the loop that handler then
        // ran dispatched the component again, under its own onMessage() (Huly QB-1278).
        // What an object left of a datagram as it ended is that datagram's sender's: dropped here with the protocol's partial
        // state, never the head of the next datagram's frame (Huly QB-1381). Not under one of its own handlers: the datagram
        // under dispatch goes on.
        if constexpr (detail::resets_input_per_read<_Derived> && qb_drops_incomplete_frames<_Derived>()) {
            if (!_on_message)
                __drop_incomplete_frame__();
        }
        _is_disposed  = detail::started_again<detail::component_t<_Derived>::has_server>(_is_disposed);
        _reason       = 0;
        _system_error = 0;
        if (!detail::made_nonblocking(detail::component_of(Derived).transport())) [[unlikely]]
            return detail::end_refused_start(this->_async_event, _system_error);
        _nonblocking = true; // what the end of its transport knows (detail::end_transport): no second call
        this->_async_event.start(handle, read_events());
        if constexpr (detail::holds_input<decltype(qb_input_holder())>) {
            if (qb_input_holder()->held_input() != 0 && takes_held_input()) [[unlikely]]
                this->_async_event.feed_event(EV_READ); // what it already holds is read from here: a restart, a transport taken over
        }
        if (_read_paused == detail::read_retained) [[unlikely]]
            slice_retained_from_loop(); // a resume made while stopped, or whose dispatch a stop() dropped: asked again
    }

    /**
     * @brief Ensures the I/O watcher is listening for read events (`EV_READ`).
     * @details If the internal `event::io` watcher (from the `base` class) is not currently set to listen for `EV_READ`,
     *          this method restarts it for `EV_READ` -- reads were paused -- and feeds it for what the transport holds.
     */
    void
    ready_to_read() noexcept {
        if (!(this->_async_event.events & EV_READ)) {
            if (reading_paused())
                return; // reading is suspended (`pause_reading()`): `resume_reading()` is what reads again
            if constexpr (detail::tls_io<_Derived>) {
                // A TLS read that waits to write reads again once that write leaves (Huly QB-1270).
                if ((this->_async_event.events & EV_WRITE) && this->_async_event.is_active())
                    return;
            }
            if (unlikely(detail::component_of(Derived).transport().native_handle() == qb::io::invalid_socket))
                return; // don't arm ev::io on an invalid fd (release OOB into anfds[-1])
            this->_async_event.start(detail::component_of(Derived).transport().native_handle(), read_events());
            feed_held_input(); // reading resumes: what the transport holds is read from here, as from start()
        }
    }

    /**
     * @brief Suspends READING: from this call no message is handed to the protocol until `resume_reading()`.
     * @details Called from the handler of a message, that message is the last of its read pass: it is consumed
     *          whole, and what follows it in the buffer -- the rest of what one read brought -- stays there. Called
     *          from anywhere else, no message is delivered from then on. Readability is no longer watched, so a peer
     *          that keeps sending fills the socket's buffer and is slowed down by its own transport. `stop()` is
     *          another thing: it stops the watcher whole, and a read pass under way still goes to its end.
     *
     *          The contract (Huly QB-1270):
     *          - `ready_to_read()` has no effect while reading is suspended; `resume_reading()` is what reads again.
     *          - The suspension lasts until `resume_reading()`, or until the connection ends: `dispose()` clears it
     *            once `on(event::disconnected&&)` has returned, and so does `reset_io_state()`. `start()` neither
     *            makes nor ends one -- a `pause_reading()` made
     *            before the first `start()`, in a session's constructor, holds from that start, and a `stop()` and a
     *            `start()` under a suspension leave it --; it asks again for the slice a resume had asked for, when
     *            a `stop()` dropped that dispatch or the resume was made while stopped. A transport another
     *            component takes over (`extractSession()`, a WebSocket upgrade) starts there unsuspended -- without
     *            what this component had retained, which stays in its buffer as any input it had not consumed.
     *          - `disconnect()` ends the connection as it always does. What the suspension retained is then never
     *            delivered: it stays in the buffer as any input that was not consumed does, until the object is
     *            destroyed or its `in()` is reset for another connection.
     *          - A peer that closes is learned of at the resume, not before: nothing watches the socket for the
     *            application meanwhile. An inactivity timeout bounds that wait.
     *          - Over TLS a handshake under way -- the first, or a renegotiation that had begun -- is read until it
     *            completes, and the application data those reads bring stays in the buffer. Nothing else is read: a
     *            renegotiation the peer asks for under the suspension waits for the resume, its request unread.
     *          - A component with no protocol in place is ended by the first readiness dispatched to it, as it
     *            always was: a suspension keeps that away over TCP, where nothing is watched, not over TLS, whose
     *            handshake is read. Install the protocol before `start()`.
     *          Not for a datagram transport, whose every read is one datagram: the call does not compile there.
     *
     *          The usual shape is one request at a time: the handler of a request calls `pause_reading()` and starts
     *          its work, and whatever completes that work calls `resume_reading()` -- the next request, already in the
     *          buffer or still in the socket, is then handed to the protocol from the loop.
     */
    void
    pause_reading() noexcept
    requires(!detail::resets_input_per_read<_Derived>)
    {
        const auto cut_short = in_message_dispatch() ? detail::read_retained : detail::read_flowing; // the pass under way ends here
        _read_paused         = static_cast<std::uint8_t>(_read_paused | detail::read_suspended | cut_short);
        suspend_read_interest();
    }

    /**
     * @brief Resumes the reading `pause_reading()` suspended; no effect when it is not suspended.
     * @details Readability is watched again. What the suspension retained -- octets in the buffer the protocol has not
     *          seen, octets a TLS session already holds -- is handed to the protocol FROM THE LOOP, in the dispatch this
     *          call asks for, before anything is read again: never from inside this call, whoever makes it. A suspension
     *          that retained nothing asks for no dispatch: the head of a message the protocol has seen waits for the
     *          octets that follow it, and no handler is called for it again. A peer
     *          that closed meanwhile is seen after that, once. Called from the handler that suspended, before it
     *          returns, the read pass simply goes on -- a protocol's destructor is not that handler: called by one
     *          while the retired protocols end, it asks the loop too.
     */
    void
    resume_reading() noexcept
    requires(!detail::resets_input_per_read<_Derived>)
    {
        if (!reading_paused())
            return;
        _read_paused = static_cast<std::uint8_t>(_read_paused & detail::read_retained);
        resume_read_interest();
    }

    /// Whether reading is suspended (`pause_reading()`), `resume_reading()` not called since.
    [[nodiscard]] bool
    reading_paused() const noexcept {
        return (_read_paused & detail::read_suspended) != 0;
    }

    /**
     * @brief Checks if the input component is currently listening for read events.
     * @return true if `EV_READ` is set in the event watcher, false otherwise: `stop()` and `disconnect()` leave it as it is.
     *
     * @note **Usage:** This method can be used to check the current state of the input component
     *       without modifying it. It's useful for debugging, logging, or conditional logic.
     *
     * @note **Example Usage:**
     * @code
     * if (this->is_reading()) {
     *   QB_LOG_DEBUG("Input component is actively reading");
     * } else {
     *   QB_LOG_DEBUG("Input component is not reading (not started yet, or paused)");
     * }
     * @endcode
     */
    [[nodiscard]] bool
    is_reading() const noexcept {
        return (this->_async_event.events & EV_READ) != 0;
    }

    /**
     * @brief Checks if the input component is connected and ready for operations.
     * @return true if not disposed and no disconnection reason is set, false otherwise.
     *
     * @note **Usage:** This method indicates whether the component is in a valid operational state.
     *       A component is considered connected if it hasn't been disposed and no disconnection
     *       has been initiated (either explicitly via `disconnect()` or due to an error).
     *
     * @note **Example Usage:**
     * @code
     * if (this->is_connected()) {
     *   // Safe to send data or perform operations
     *   this->switch_protocol<MyProtocol>(*this);
     * } else {
     *   QB_LOG_WARN("Component is disconnected, cannot perform operations");
     * }
     * @endcode
     *
     * @note This method does not check the underlying transport state (e.g., socket validity).
     *       It only checks the internal state flags. The component may still be in the process
     *       of disconnecting even if this returns true momentarily.
     */
    [[nodiscard]] bool
    is_connected() const noexcept {
        return !_is_disposed && _reason == 0;
    }

    /**
     * @brief Checks if there is pending data to be read from the input buffer.
     * @return true if the protocol indicates there is data available in the input buffer, false otherwise.
     *
     * @note **Usage:** This method checks if there is unprocessed data in the input buffer that
     *       the protocol has not yet consumed. This is useful for determining if more data needs
     *       to be read or if the buffer is empty.
     *
     * @note **Example Usage:**
     * @code
     * if (this->has_pending_data()) {
     *   QB_LOG_DEBUG("Input buffer contains " << this->in().size() << " bytes of unprocessed data");
     *   // The protocol may need more data to complete a message, or there may be multiple messages
     * } else {
     *   QB_LOG_DEBUG("Input buffer is empty or all data has been processed");
     * }
     * @endcode
     *
     * @note This method requires a valid protocol (`_protocol != nullptr` and `_protocol->ok() == true`).
     *       If no protocol is set or the protocol is invalid, this method returns false.
     */
    [[nodiscard]] bool
    has_pending_data() const noexcept {
        return _protocol->ok()
               && detail::asked<detail::operation::pending_read>(static_cast<_Derived const &>(*this)).pendingRead()
                      > 0; // sentinel ok()==false ⇒ no data
    }

    /**
     * @brief Gets the maximum allowed message size for DoS protection.
     * @return The current maximum message size in bytes.
     *
     * @note **Usage:** This method returns the configured maximum message size limit.
     *       Messages exceeding this size will cause the protocol to be marked as invalid
     *       and trigger a disconnection with `reason = -2` (Message too large).
     *
     * @note **Default:** The default value is `QB_MAX_MESSAGE_SIZE` (100 MiB unless the build defines it).
     *       This can be changed at runtime via `set_max_message_size()`.
     *
     * @note **Example Usage:**
     * @code
     * std::size_t current_limit = this->max_message_size();
     * QB_LOG_INFO("Current message size limit: " << current_limit << " bytes");
     * @endcode
     */
    [[nodiscard]] std::size_t
    max_message_size() const noexcept {
        return _max_message_size;
    }

    /**
     * @brief Sets the maximum allowed message size for DoS protection.
     * @param size Maximum message size in bytes. Must be greater than 0.
     *
     * @note **Usage:** This method allows configuring the maximum message size limit at runtime.
     *       Messages exceeding this size will cause the protocol to be marked as invalid
     *       and trigger a disconnection with `reason = -2` (Message too large).
     *
     * @note **Security:** Setting a very large value may expose the application to DoS attacks
     *       via oversized messages. Setting it too small may cause legitimate large messages
     *       to be rejected. Choose a value appropriate for your application's needs.
     *
     * @note **Example Usage:**
     * @code
     * // Set a custom limit of 5MB
     * this->set_max_message_size(5 * 1024 * 1024);
     *
     * // Or use a smaller limit for a specific use case
     * this->set_max_message_size(1024 * 1024); // 1MB
     * @endcode
     */
    void
    set_max_message_size(std::size_t size) noexcept {
        _max_message_size = size;
    }

    /**
     * @brief Gets the disconnection reason code.
     * @return The reason code for disconnection. Returns `0` if no disconnection has been initiated.
     *
     * @note **Usage:** This method returns the reason code that was set via `disconnect()` or
     *       automatically set by the framework when an error occurs. Common values:
     *       - `0`: No disconnection initiated (normal state)
     *       - `1`: User-initiated disconnect
     *       - `> 0`: Reserved for application-specific use (e.g., `qbm-http` uses 0-5)
     *       - `-1`: Protocol error (automatic, from qb-io)
     *       - `-2`: Message too large (DoS protection, automatic)
     *       - `-3`: Buffer size limit exceeded (DoS protection, automatic)
     *       - `-4`: One of its handlers threw (`handler_error`, automatic, Huly QB-1283)
     *
     * @note **Example Usage:**
     * @code
     * if (this->disconnection_reason() != 0) {
     *   QB_LOG_WARN("Disconnection reason: " << this->disconnection_reason());
     * }
     * @endcode
     */
    [[nodiscard]] int
    disconnection_reason() const noexcept {
        return _reason;
    }

    /**
     * @brief Gets the system error code from the last I/O operation.
     * @return The error kept as the error of the call that ended the connection: the system's (errno), or after a TLS
     *         failure the TLS marker, `qb::io::ssl::failure_marker` -- no system error to read in `std::system_category()`.
     *
     * @note **Usage:** a number for diagnostics, `0` when none. What ended the connection is the event's `error_code` --
     *       the system's error, or what TLS recorded (`transport().tls_failure()`, readable after the end) --: read it there.
     *
     * @note **Example Usage:**
     * @code
     * void on(qb::io::async::event::disconnected &&event) {
     *   if (event.error_code) // the system's error, or what TLS recorded; its text, OpenSSL's reason
     *     QB_LOG_WARN("Connection lost: " << event.error_code.message() << ' ' << event.message);
     * }
     * @endcode
     */
    [[nodiscard]] int
    system_error() const noexcept {
        return _system_error;
    }

    /**
     * @brief Stops I/O operations without triggering disconnection cleanup.
     * @details Stops the event watcher and pauses all I/O operations, but does not call `dispose()`
     *          or trigger `event::disconnected`. This allows the component to be restarted later
     *          via `start()` without going through the full disconnection/reconnection cycle.
     *
     * @note **Usage:** This method is useful for temporarily pausing I/O operations (e.g., during
     *       maintenance, rate limiting, or when waiting for external conditions). Unlike `disconnect()`,
     *       this does not mark the component as disposed, so it can be resumed by calling `start()` again.
     *
     * @note **Example Usage:**
     * @code
     * // Temporarily pause reading
     * this->stop();
     *
     * // Later, resume operations
     * this->start();
     * @endcode
     *
     * @note **Difference from `disconnect()`:** `disconnect()` initiates a full cleanup cycle
     *       and triggers `event::disconnected`, while `stop()` only pauses operations and can be resumed.
     */
    void
    stop() noexcept {
        this->_async_event.stop();
    }

    /**
     * @brief Gets the total number of bytes read from the transport.
     * @return The cumulative count of bytes read since the component was created.
     *
     * @note **Usage:** This counter is incremented each time data is successfully read from the transport.
     *       It's useful for monitoring, statistics, and debugging purposes.
     *
     * @note **Example Usage:**
     * @code
     * std::size_t total_read = this->bytes_read();
     * QB_LOG_INFO("Total bytes read: " << total_read);
     * @endcode
     */
    [[nodiscard]] std::size_t
    bytes_read() const noexcept {
        return _bytes_read;
    }

    /**
     * @brief Gets the total number of messages successfully processed.
     * @return The cumulative count of messages that have been successfully parsed and processed.
     *
     * @note **Usage:** This counter is incremented each time a complete message is successfully
     *       processed by the protocol. It's useful for monitoring message throughput and statistics.
     *
     * @note **Example Usage:**
     * @code
     * std::size_t msg_count = this->messages_processed();
     * QB_LOG_INFO("Messages processed: " << msg_count);
     * @endcode
     */
    [[nodiscard]] std::size_t
    messages_processed() const noexcept {
        return _messages_processed;
    }

    /**
     * @brief Initiates a graceful disconnection of the input component.
     * @param reason An optional integer code indicating the reason for disconnection. Common values:
     *               - `0`: Normal shutdown (peer closed connection)
     *               - `1`: User-initiated disconnect (default)
     *               - `> 0`: Reserved for application-specific use (e.g., `qbm-http` uses 0-5)
     *               - `-1`: Protocol error (automatic, from qb-io)
     *               - `-2`: Message too large (DoS protection, automatic)
     *               - `-3`: Buffer size limit exceeded (DoS protection, automatic)
     *               - `-4`: One of its handlers threw (`handler_error`, automatic, Huly QB-1283)
     *               This value will be passed in the `event::disconnected` if that event is handled by the derived class.
     * @details Sets an internal flag (`_reason`) with the provided reason and feeds an `EV_UNDEF` event to the listener.
     *          This typically causes the `on(event::io&)` handler to enter its error path during the next event loop cycle,
     *          leading to the invocation of the `dispose()` method for cleanup.
     *
     * @note **Actor Integration:** When used within a `qb::Actor`, calling `disconnect()` will trigger
     *       `on(event::disconnected&&)` if implemented, allowing the actor to handle the disconnection
     *       gracefully (e.g., attempt reconnection, notify other actors, or call `kill()`).
     *
     * @note **Example Usage:**
     * @code
     * #include <qb/io/async.h>
     * class MyClient : public qb::io::use<MyClient>::tcp::client<> {
     * public:
     *   void finish() {
     *     // Ask for a graceful disconnect after writing the queued data.
     *     this->disconnect(0);
     *   }
     *
     *   // The handler receives both the reason and any transport error.
     *   void on(qb::io::async::event::disconnected const& event) {
     *     if (event.reason == 0 && !event.error_code) { // a reset, a TLS failure: reason 0 and their error
     *       QB_LOG_INFO("Disconnected normally");
     *     } else {
     *       QB_LOG_WARN("Disconnected: reason " << event.reason << ", " << event.error_code.message());
     *     }
     *     // Optionally attempt reconnection or call kill()
     *   }
     * };
     * @endcode
     *
     * @note This method is safe to call multiple times; subsequent calls will update the reason code
     *       but the disconnection process will only occur once.
     *
     * @note **Reason `0` caveat.** Internally, `_reason == 0` is the sentinel meaning
     *       "no disconnect pending". An explicit user call of `disconnect(0)` is therefore
     *       remapped to `disconnect_reason::user_initiated` (`1`), which is semantically
     *       closer to what the caller meant (the `0` / `peer_closed` code is generated
     *       automatically when the kernel reports EOF on the socket). Use the
     *       `disconnect(disconnect_reason)` overload for the strongly-typed path.
     */
    void
    disconnect(int reason = 1) noexcept {
        _reason = reason ? reason : static_cast<int>(event::disconnect_reason::user_initiated);
        detail::feed_own_watcher(this->_async_event, EV_UNDEF); // dropped after the thread's loop (Huly QB-1246)
    }

    /**
     * @brief Strongly-typed overload accepting a `disconnect_reason` enum value.
     * @param reason Typed reason code. Equivalent to calling the `int` overload with
     *               `static_cast<int>(reason)`, with the same `peer_closed`→`user_initiated`
     *               remap when the caller explicitly chose `peer_closed`.
     */
    void
    disconnect(event::disconnect_reason reason) noexcept {
        disconnect(static_cast<int>(reason));
    }

private:
    friend class listener::RegisteredKernelEvent<event::io, input>;
    friend class detail::protocol_list; // protocols_ended()

    /**
     * @brief Processes messages from the input buffer using the protocol.
     * @return true if processing succeeded, false if an error occurred.
     * @details What a handler throws through its protocol is contained here (Huly QB-1283): logged, and a connection
     *          ends -- the reason set (`handler_error`), as by a `disconnect()` the handler made: the message flushed, the
     *          pass ended. A datagram object -- one socket for every peer -- goes on: the rest of this datagram is
     *          dropped, and the pass ends with it.
     *          A throw ends the pass, so the `try` stands around its loop, which is a function of its own: in a function
     *          that holds a `try`, MSVC keeps in memory, at each message, every value that lives across it.
     */
    bool
    process_messages() noexcept {
        std::size_t to_flush = __nothing__; // of the message whose handler runs
        const auto  frame    = detail::acceptor_frame_for(Derived);
        try {
            return process_messages(to_flush, frame);
        } catch (...) {
            if constexpr (detail::is_acceptor<_Derived>) {
                if (frame.destroyed()) [[unlikely]]
                    return false;
            }
            if constexpr (detail::resets_input_per_read<_Derived>) {
                if (!_reason) {
                    detail::drop_datagram_on_handler_exception(Derived, *this->_protocol);
                    to_flush    = __nothing__;
                    _on_message = false;
                } else // the handler disconnect()ed it before it threw: that end stands
                    detail::log_handler_exception("on(message)", "the datagram object ends: its handler disconnected it first");
            } else
                detail::end_on_handler_exception(*this, "on(message)");
        }
        return __end_pass__(to_flush);
    }

    static constexpr std::size_t __nothing__ = 0; /**< No message to flush: a message has one octet or more. */

    /// The loop of `process_messages()`, without a `try`: kept out of line with MSVC, which can inline it into the function
    /// that holds the `try`. What a handler throws leaves it, `to_flush` saying what the message has to flush.
#if defined(_MSC_VER) && !defined(__clang__)
    QB_NOINLINE
#else
    QB_GNU_ALWAYS_INLINE
#endif
    bool
    process_messages(std::size_t &to_flush, [[maybe_unused]] const auto &frame) {
        _on_message     = true;
        std::size_t ret = this->_protocol->getMessageSize();
        while (ret != 0) {
            // onMessage() may switch_protocol() (e.g. handshake → HTTP/2 upgrade) or even clear_protocols() (retired: destroyed
            // once this read pass returns, QB-1278). The OLD protocol's should_flush() governs flushing the bytes of THIS
            // message, and it is a per-protocol invariant (no setter is ever called after construction): read here, before
            // the handler, it leaves nothing of the old protocol to read after it.
            auto *const protocol              = this->_protocol;
            const auto  frame_exceeds_pending = [&]() noexcept {
                if constexpr (detail::resets_input_per_read<_Derived>) {
                    if (!protocol->ok())
                        return true; // the framer refused the datagram, whatever size it answered with (Huly QB-1381)
                }
                if (!protocol->should_flush()) {
                    to_flush = __nothing__;
                    return false;
                }
                to_flush = ret;
                if constexpr (requires {
                                  detail::component_of(Derived).in();
                                  detail::asked<detail::operation::pending_read>(Derived).pendingRead();
                              })
                    return ret > detail::asked<detail::operation::pending_read>(Derived).pendingRead();
                else
                    return false;
            };
            // Security check: prevent DoS via oversized messages.
            if (unlikely(ret > _max_message_size || frame_exceeds_pending())) {
                if constexpr (detail::resets_input_per_read<_Derived>)
                    return __refused_datagram__();
                else {
                    this->_protocol->not_ok();
                    _system_error = 0;
                    _reason       = -2; // Message too large (DoS protection)
                    _on_message   = false;
                    return false;
                }
            }
            protocol->onMessage(ret);
            if constexpr (detail::is_acceptor<_Derived>) {
                if (frame.destroyed()) [[unlikely]]
                    return false;
            }
            ++_messages_processed; // Update statistics: message successfully processed
            // One branch for what ends the pass here: a reason, a suspension of reading -- and the CURRENT protocol's end, or
            // its drop by onMessage() (clear_protocols() with no replacement), after which _protocol is the NoProtocol
            // sentinel, whose ok() is false: no per-message null check. The attribute, not `unlikely()`: clang and MSVC lay
            // a block out by it alone.
            if ((_reason | _read_paused) != 0 || !this->_protocol->ok()) [[unlikely]]
                return __end_pass__(to_flush);
            __consume__(to_flush);
            ret = this->_protocol->getMessageSize();
            if (ret != 0 && lost_its_transport()) [[unlikely]]
                break; // asked where another message waits: none is given to an object whose handler closed its transport
        }
        _on_message = false;
        // A framer that rejects its input invalidates itself and answers 0 -- a zero-length size
        // header, a malformed frame start -- which ends the loop above like "need more bytes". Seen
        // here, on the event that carried the bad bytes, or the connection would wait for another
        // event that a silent peer never sends (Huly QB-293). One predicted branch per read event.
        if (likely(this->_protocol->ok()))
            return true;
        if (lost_its_transport())
            return true; // refused, what followed the message whose handler closed it: its caller ends the pass
        if constexpr (detail::resets_input_per_read<_Derived>) {
            // The framer's own refusal, here alone: the protocol was usable when it was asked, and no handler has run since.
            if (!_reason && this->_protocol != no_protocol())
                return __refused_datagram__();
        }
        return __end_pass__(__nothing__);
    }

    /// The protocol refused the datagram: dropped, and the pass goes on to its end (`detail::drop_refused_datagram()`).
    /// @return What `process_messages()` returns.
    bool
    __refused_datagram__() noexcept {
        detail::drop_refused_datagram(Derived, *this->_protocol);
        _on_message = false;
        return true;
    }

    /// Flushes the message whose handler returned, `to_flush` octets, or nothing. A program's own `flush()` is called for a
    /// message alone; qb's does nothing for `__nothing__`, and the loop has no test of it.
    QB_GNU_ALWAYS_INLINE void
    __consume__(std::size_t const to_flush) noexcept {
        if constexpr (!requires {
                          requires detail::flushes_an_input_stream<decltype(&detail::asked_t<detail::operation::flush, _Derived>::flush)>;
                      }) {
            if (to_flush == __nothing__) [[unlikely]]
                return;
        }
        detail::asked<detail::operation::flush>(Derived).flush(to_flush);
    }

    /// The end of a pass whose message, `to_flush` octets, is still in the buffer -- or none --: a reason is set, the
    /// protocol ended, or the handler of the message suspended reading (`pause_reading()`). That message is then the last of
    /// the pass, consumed whole, and what follows it stays in the buffer for the resume: neither an error nor an end. A
    /// message that suspends AND ends the protocol ends it.
    /// @return What `process_messages()` returns.
    QB_NOINLINE QB_COLD bool
    __end_pass__(std::size_t const to_flush) noexcept {
        if constexpr (detail::resets_input_per_read<_Derived>) {
            // The protocol refused the message it was handed (`IProtocol::refuse_message()`, Huly QB-1423): no message processed.
            if (!_reason && detail::datagram_refusal::in_on_message(*this->_protocol)) {
                --_messages_processed;
                return __refused_datagram__();
            }
        }
        const bool ends = _reason || !this->_protocol->ok();
        if (to_flush != __nothing__ && (_reason || !ends)) // a message that ended its protocol stays
            detail::asked<detail::operation::flush>(Derived).flush(to_flush);
        _on_message = false;
        if (ends && !_reason) {
            _system_error = 0;
            _reason       = -1; // Protocol error / protocol gone
        }
        return !ends;
    }

    /**
     * @brief Handles post-read processing (eof, pending_read events), then, on a datagram transport, drops the
     *        incomplete frame the datagram ended with.
     */
    void
    handle_post_read() {
        if constexpr (qb::has_on<_Derived, event::pending_read> || qb::has_on<_Derived, event::eof>) {
            // What the handler throws is contained here (Huly QB-1283) -- a connection ends (`handler_error`), a
            // datagram object goes on: unwound to the listener, it skipped what the caller does after this -- the
            // input a TLS transport holds fed again -- and the session could wait for a readiness that never comes.
            const auto pendingRead = detail::asked<detail::operation::pending_read>(Derived).pendingRead();
            if (pendingRead) {
                if constexpr (qb::has_on<_Derived, event::pending_read>) {
                    detail::run_session_handler<detail::after_throw_of<_Derived>>(*this, "on(event::pending_read)", [this, pendingRead] {
                        auto evt__pending_read = event::pending_read{pendingRead};
                        Derived.on(std::move(evt__pending_read));
                    });
                }
            } else {
                if constexpr (qb::has_on<_Derived, event::eof>) {
                    detail::run_session_handler<detail::after_throw_of<_Derived>>(*this, "on(event::eof)", [this] {
                        auto evt__eof = event::eof{};
                        Derived.on(std::move(evt__eof));
                    });
                }
            }
        }
        // A datagram carries whole frames (Huly QB-303). What the protocol left is an incomplete frame of THIS
        // datagram's sender, just reported as `pending_read`; kept, it became the head of the next datagram's
        // frame -- another sender's, answered to that sender. Dropped here with the protocol's partial state.
        if constexpr (qb_drops_incomplete_frames<_Derived>())
            __drop_incomplete_frame__();
    }

    /// Drops what the protocol left of a read: the octets of an incomplete frame, with the protocol's partial state. That
    /// state goes at the end of every datagram, one with nothing left too (Huly QB-1381): a protocol that takes a frame's
    /// header off the buffer (`size_as_header`) keeps in itself alone what the header said.
    void
    __drop_incomplete_frame__() noexcept {
        const bool left = detail::asked<detail::operation::pending_read>(Derived).pendingRead() != 0;
        if (left)
            detail::asked<detail::operation::reset_input>(Derived).in().reset();
        if constexpr (detail::resets_input_per_read<_Derived>)
            this->_protocol->reset();
        else if (left)
            this->_protocol->reset();
    }

    /// The transport, as the class that says what it holds below its descriptor (`detail::holds_input`): the component's,
    /// where a class of the program's says so (`holds_input`); qb's TLS transport, whatever a class built on it
    /// declares; null for any other, whose `held_input()` is the program's. Asked here, where the base can name what its
    /// component keeps from everyone else.
    // The mark is read through `enable_if_t`: in a member of a class template, g++ 14 finds `requires { requires
    // std::bool_constant<component_type::holds_input>::value; }` false for a mark that is there, without a word.
    [[nodiscard]] QB_GNU_ALWAYS_INLINE auto
    qb_input_holder() noexcept {
        auto &component      = detail::component_of(Derived);
        using component_type = std::remove_reference_t<decltype(component)>;
        if constexpr (requires { typename std::enable_if_t<component_type::holds_input>; })
            return std::addressof(component);
        else if constexpr (qb::detail::derives_from<qb::io::transport::stcp, component_type>) {
            if constexpr (requires { static_cast<qb::io::transport::stcp &>(component); })
                return std::addressof(static_cast<qb::io::transport::stcp &>(component));
            else
                return nullptr;
        } else
            return nullptr;
    }

    /// Whether a dispatch may be asked for what the transport holds: the watcher started, no suspension, a protocol.
    [[nodiscard]] bool
    takes_held_input() const noexcept {
        return this->_async_event.is_active() && !reading_paused() && _protocol->ok();
    }
    QB_NOINLINE void         feed_held_input() noexcept; ///< A transport's held input is read readiness: at the end of this file.
    QB_MSVC_FORCEINLINE void feed_held_input(std::size_t taken) noexcept; ///< After a read that took `taken` octets: the test before that feed.

    /**
     * @brief Internal I/O event handler, called by the listener when `event::io` triggers for read readiness.
     * @param event The `event::io` that was triggered. `event._revents` contains the actual events (e.g., `EV_READ`).
     * @details
     * This is the core logic for handling incoming data.
     * If not currently processing a message (`_on_message` is false to prevent re-entrance), no disconnection is pending (`_reason` is 0),
     * and the protocol is valid (`_protocol->ok()`):
     * 1. If `EV_READ` is set in `event._revents`, it attempts to read data from `_Derived::read()` into the input buffer.
     * 2. If the read is successful (returns >= 0 bytes), it processes messages via `process_messages()`.
     * 3. After processing, it calls `_Derived::eof()` and handles pending_read/eof events.
     * If any OS-level read error occurs (read returns < 0) or if `_reason` is set (due to `disconnect()` call), it calls `dispose()`.
     * Over TLS (Huly QB-1270): a read that must write first -- a handshake message answering what it took, which the
     * socket refused -- answers -1 with a would-block and `read_wants_write()`: writability is watched instead of
     * readability, and the read made again when it comes. Before 3.4 it waited for readability, and a peer waiting for
     * that message stalled the connection.
     */
    void
    on(event::io const &event) {
        constexpr const auto        invalid_ret = static_cast<std::size_t>(-1);
        [[maybe_unused]] const auto frame       = detail::acceptor_frame_for(Derived);
        // Keep a strong reference to prevent UAF for the entire duration of this handler:
        //   - When process_messages() triggers extractSession() (e.g. WebSocket upgrade), the io_handler drops the last shared_ptr to *this.
        //   - When dispose() invokes Derived.on(event::disconnected) and the
        //     user handler decides to release the last shared_ptr (typical
        //     "self-managing" actor pattern), *this would be destroyed before
        //     dispose() reaches `_async_event.stop()` further down the call stack.
        // The guard MUST be acquired before any branch that can reach
        // dispose() — including the goto-error path triggered by an external
        // disconnect() — not only the EV_READ branch.
        // Stored as shared_ptr<void> so it works when _Derived inherits from
        // enable_shared_from_this<Base> where Base != _Derived (e.g. HTTP CRTP sessions).
        // Declaration is at function scope (above all goto targets) to satisfy
        // C++ goto-past-initialization rules.
        std::shared_ptr<void> _self_guard;

        if (_on_message) {
            // Refused. Under a read pass, what the component itself asked this dispatch for is made good when the
            // handler returns: the slicing loop tests a disconnection, goes on after a resume, and the read's end
            // feeds held input again -- not a readiness the loop reported by itself, which a level-triggered
            // backend reports again. Under the end of retired protocols nothing follows: the list keeps what was
            // refused and hands it back (protocols_ended()). The loop's error under a read pass needs no keeping: the
            // nested dispatch rewrote the event this one was handed, its watcher's own: the test after the read meets it.
            static_assert(detail::protocol_list::told<base_io_t>, "befriend detail::protocol_list: it calls protocols_ended()");
            _protocol_list.dispatch_refused(detail::refused_for(event._revents));
            return;
        }

        if constexpr (qb::has_shared_from_this<_Derived>) {
            try {
                _self_guard = Derived.shared_from_this();
            } catch (std::bad_weak_ptr const &) {
            }
        } else if constexpr (requires { detail::component_of(Derived).shared(); }) {
            _self_guard = detail::component_of(Derived).shared();
        }

        if (_reason || !_protocol->ok()) {
            // Protocol error — or no protocol at all (the NoProtocol sentinel reads ok() == false) — where no reason was
            // given; one that was -- by disconnect(), by a handler's exception -- stands (Huly QB-1394).
            if (!_reason && _system_error == 0) // an error set before any dispatch is a refused start's (detail::end_refused_start)
                _reason = -1;                   // Use reason code -1 for protocol errors (reserved for qb-io)
            goto error;
        }

        if (likely(event._revents & EV_READ)) {
            // Reading suspended, or resumed with input the suspension retained: off this path (`suspended_read()`).
            if (_read_paused != detail::read_flowing) [[unlikely]] {
                const auto outcome = suspended_read();
                if (outcome == detail::suspended_dispatch::closed)
                    goto closed;
                if (outcome == detail::suspended_dispatch::failed)
                    goto error;
                goto dispatched;
            }
            auto ret = static_cast<std::size_t>(detail::asked<detail::operation::read>(Derived).read());
            if (unlikely(ret == invalid_ret)) {
                if (qb::io::socket::not_recv_error(qb::io::socket::get_last_errno())) {
                    if constexpr (detail::tls_io<_Derived>) {
                        if (qb::detail::tls_part(detail::component_of(Derived).transport()).read_wants_write())
                            watch_write_for_read();
                    }
                    if constexpr (detail::is_acceptor<_Derived>)
                        Derived.qb_accept_refused(); // no descriptor for the connection that waits: it rests (Huly QB-1383)
                    goto dispatched;
                }
                goto error;
            }
            if constexpr (detail::resets_input_per_read<_Derived>) {
                // One datagram taken off the socket and dropped -- longer than what a read keeps, or refused by the system
                // for itself (Huly QB-1284): never the end of an object that serves every peer. The next datagram comes
                // at the next readiness, as after a read that would block.
                if (unlikely(ret == static_cast<std::size_t>(qb::io::ErrDatagramDropped)))
                    goto dispatched;
            }

            // Check for buffer size limit exceeded (DoS protection)
            if (unlikely(ret == static_cast<std::size_t>(-2))) {
                _system_error = 0;
                _reason       = -3; // Buffer size limit exceeded (DoS protection)
                goto error;
            }

            // Update statistics
            _bytes_read += ret;
            // Retired protocols end once the dispatch has returned (QB-1278); the dispatch first, in a statement of its own.
            const bool alive = process_messages();
            if constexpr (detail::is_acceptor<_Derived>) {
                if (frame.destroyed()) [[unlikely]]
                    return;
            }
            const bool goes_on = _protocol_list.end_dispatch<&input::_protocol_list, &input::_on_message>(alive, *this);
            if (lost_its_transport()) [[unlikely]]
                goto closed;
            if (!goes_on)
                goto error;

            detail::asked<detail::operation::eof>(Derived).eof();
            handle_post_read();
            if constexpr (detail::declares_one_of<_Derived, event::pending_read, event::eof>) {
                if (lost_its_transport()) [[unlikely]]
                    goto closed;
            }
            feed_held_input(ret);
        } else {
            if constexpr (detail::tls_io<_Derived>) {
                if (event._revents & EV_WRITE) {
                    read_after_write(); // writability, asked only by a TLS read that had to write first: read again
                    goto dispatched;
                }
            }
            goto error;
        }
    dispatched:
        if (!detail::killed_by_its_loop(this->_async_event._revents)) [[likely]] // the watcher's own: nothing kept live
            return;
        _system_error = detail::set_killed_error_of(Derived); // every exit, after the read: the socket refused for good
        goto error;
    closed:
        // A handler closed the transport: the object ends here, or it was let go, and its pass with it (Huly QB-1424).
        if constexpr (detail::timeout_of_two_io_bases<_Derived>)
            detail::closed_by_a_handler::after(Derived); // its other base has no transport either
        if (!ends_by_its_own_close())
            return;
    error:
        // No Windows would-block exemption (Huly QB-294): a genuine would-block goes to `dispatched:` on not_recv_error();
        // a read that failed reports its own error (EBADF for a descriptor closed behind the object), a watcher its
        // loop killed what set_killed_error() set, every other path a reason -- a WSAEWOULDBLOCK here is a stale one.
        if (_system_error == 0 && (!_reason || detail::killed_by_its_loop(this->_async_event._revents))) // a kill under a reason: refused too
            _system_error = _reason ? detail::set_killed_error_of(Derived) : qb::io::socket::get_last_errno();
        dispose();
    }

private:
    /**
     * @brief Whether this object has no transport any more: a handler that has just returned closed it -- `close()`,
     *        `transport().close()` --, or handed it over (Huly QB-1424).
     * @details The one question of a dispatch, asked where a handler returned to it, before anything else of the pass: the
     *          number the descriptor had is the system's, which may have given it to another object already. Nothing more is
     *          read, written, dispatched or asked of the loop then: the pass goes to `closed:`.
     */
    [[nodiscard]] QB_GNU_ALWAYS_INLINE bool
    lost_its_transport() noexcept {
        if constexpr (requires { detail::component_of(Derived).transport().native_handle() == qb::io::invalid_socket; })
            return detail::component_of(Derived).transport().native_handle() == qb::io::invalid_socket;
        else
            return false;
    }

    /// Whether an object that lost its transport ends there, as `disconnect()` ends it: with the reason it was given,
    /// `user_initiated` otherwise, and no error. Not one that was stopped, or whose transport was handed over -- a session
    /// taken out of its server --: it is told nothing, as by `stop()`.
    [[nodiscard]] bool
    ends_by_its_own_close() noexcept {
        return detail::ends_by_its_own_close(this->_async_event, _is_disposed, _reason, _system_error);
    }
    friend struct detail::closed_by_a_handler; // the same question, asked from outside a dispatch of this base

    /**
     * @brief A TLS read that must write before it reads -- a handshake message answering what it took -- could not,
     *        the socket refusing that write (`read_wants_write()`, Huly QB-1270): writability is watched instead of
     *        readability, and the read made again when it comes. The peer usually waits for that message: on
     *        readability alone the connection stalled. And OpenSSL reads nothing before that write leaves: with input
     *        already queued, readability would dispatch the read again on every pass.
     */
    QB_NOINLINE QB_COLD void
    watch_write_for_read() noexcept {
        this->_async_event.set(EV_WRITE);
    }

    /// Whether a read pass is on the stack, whose loop goes on when a handler returns. Not while the retired protocols end:
    /// the flag is raised around that too, and nothing is sliced after it (Huly QB-1278).
    [[nodiscard]] bool
    in_message_dispatch() const noexcept {
        return _on_message && !_protocol_list.ending();
    }

    /// The events a start() arms: a TLS read that waited to write when the object was stopped, or that begins the
    /// handshake, waits for writability; a component whose reading is suspended watches nothing, unless its transport
    /// needs the reads itself.
    [[nodiscard]] int
    read_events() noexcept {
        if constexpr (detail::tls_io<_Derived>) {
            if (qb::detail::tls_part(detail::component_of(Derived).transport()).read_wants_write())
                return EV_WRITE;
        }
        if (reading_paused() && !transport_needs_read()) [[unlikely]]
            return EV_NONE; // reading suspended before this start (`pause_reading()`): nothing is watched for the application
        return EV_READ;
    }

    /// The writability watch_write_for_read() asked for came: readability alone again, and the read made again now.
    QB_NOINLINE QB_COLD void
    read_after_write() noexcept {
        this->_async_event.set(EV_READ);
        this->_async_event.feed_event(EV_READ);
    }

    // ---- Reading suspended (`pause_reading()`, Huly QB-1270): everything but two tests is here, out of line -------

    /// Whether the transport itself needs reads while the application's are suspended: a TLS handshake under way, the
    /// first or a later one (`handshaking()`).
    [[nodiscard]] bool
    transport_needs_read() noexcept {
        if constexpr (detail::tls_io<_Derived>)
            return qb::detail::tls_part(detail::component_of(Derived).transport()).handshaking();
        else
            return false;
    }

    /// Whether the input buffer holds octets.
    [[nodiscard]] bool
    buffers_input() noexcept {
        if constexpr (requires { detail::asked<detail::operation::pending_read>(Derived).pendingRead(); })
            return detail::asked<detail::operation::pending_read>(Derived).pendingRead() != 0;
        else
            return false;
    }

    /// Readability is no longer watched for the application -- unless the transport needs the reads itself.
    QB_NOINLINE QB_COLD void
    suspend_read_interest() noexcept {
        if ((this->_async_event.events & EV_READ) && !transport_needs_read())
            this->_async_event.set(this->_async_event.events & ~EV_READ);
    }

    /// The resume: readability watched again -- the mask alone, a stopped watcher stays stopped --, and, outside a read
    /// pass, when the suspension retained input, the dispatch that slices it asked of the loop
    /// (`slice_retained_from_loop()`).
    QB_NOINLINE QB_COLD void
    resume_read_interest() noexcept {
        if (!(this->_async_event.events & EV_READ)) {
            int awaited = EV_READ; // a TLS read that waits to write reads again once that write leaves
            if constexpr (detail::tls_io<_Derived>) {
                if (qb::detail::tls_part(detail::component_of(Derived).transport()).read_wants_write())
                    awaited = EV_WRITE;
            }
            this->_async_event.set(this->_async_event.events | awaited);
        }
        // The handler that suspended resumed before it returned: its read pass goes on by itself. Not a protocol's
        // destructor that resumes while the retired protocols end: no read pass follows it (Huly QB-1278).
        if (in_message_dispatch())
            _read_paused = detail::read_flowing;
        else
            slice_retained_from_loop();
    }

    /// What a suspension retained is sliced by a dispatch asked of the loop, never by the call that ends the
    /// suspension. Owed (`read_retained`) until that dispatch: a watcher that is stopped is asked nothing now,
    /// and a `stop()` drops what was asked -- `start()` asks again. With nothing retained the reading goes on, and what
    /// the transport holds is asked for as after a read.
    QB_NOINLINE QB_COLD void
    slice_retained_from_loop() noexcept {
        if (_read_paused == detail::read_retained && _protocol->ok() && buffers_input()) {
            if (this->_async_event.is_active())
                this->_async_event.feed_event(EV_READ);
        } else {
            _read_paused = detail::read_flowing;
            feed_held_input();
        }
    }

    /// A dispatch of this component was REFUSED while retired protocols ended -- one of their destructors ran the loop
    /// under the raised flag, and no slicing loop follows to make good the slice a `resume_reading()` owes, the
    /// teardown a `disconnect()` fed, input the transport holds below its descriptor, the loop's error
    /// (`detail::protocol_list::dispatch_refused()`). Asked of the loop again, as it was asked: the loop's
    /// error as itself, the event a `disconnect()` feeds, whatever the watcher's state; a
    /// readiness only of a watcher still started -- `start()` asks again (Huly QB-1278).
    QB_NOINLINE QB_COLD void
    protocols_ended(std::uint32_t const refused) noexcept {
        if ((refused & detail::refused_error) != 0u)
            detail::feed_own_watcher(this->_async_event, EV_ERROR | EV_READ | EV_WRITE); // never EV_UNDEF: no kill
        else if ((refused & detail::refused_more) != 0u)
            detail::feed_own_watcher(this->_async_event, EV_UNDEF);
        else if (this->_async_event.is_active())
            this->_async_event.feed_event(static_cast<int>(refused));
    }

    /**
     * @brief The read branch of a dispatch for a component whose reading is not flowing.
     * @details Resumed with input retained: that input is sliced, then nothing more is done in this dispatch --
     *          readability is watched again, so what the socket holds, an end included, comes at the next pass, after
     *          what was retained and once; what a TLS session holds is asked for (`feed_held_input()`). Suspended:
     *          nothing is read for the application, and the dispatch -- a readiness queued before the suspension -- is
     *          served. Over TLS a handshake under way needs its reads: they are made, what they bring of the
     *          application's is retained, and readability is watched for as long as that handshake lasts. A renegotiation
     *          the peer asks for waits for the resume, in the socket or in OpenSSL.
     */
    QB_NOINLINE QB_COLD auto
    suspended_read() noexcept -> detail::suspended_dispatch {
        if (!reading_paused()) {
            _read_paused       = detail::read_flowing;
            const bool alive   = process_messages();
            const bool goes_on = _protocol_list.end_dispatch<&input::_protocol_list, &input::_on_message>(alive, *this);
            if (lost_its_transport())
                return detail::suspended_dispatch::closed;
            if (!goes_on)
                return detail::suspended_dispatch::failed;
            detail::asked<detail::operation::eof>(Derived).eof();
            handle_post_read();
            if constexpr (detail::declares_one_of<_Derived, event::pending_read, event::eof>) {
                if (lost_its_transport())
                    return detail::suspended_dispatch::closed;
            }
            feed_held_input();
            return detail::suspended_dispatch::served;
        }
        if constexpr (detail::tls_io<_Derived>) {
            if (!transport_needs_read()) {
                suspend_read_interest();
                return detail::suspended_dispatch::served;
            }
            const auto ret = static_cast<std::size_t>(detail::asked<detail::operation::read>(Derived).read());
            if (ret == static_cast<std::size_t>(-1)) {
                if (qb::io::socket::not_recv_error(qb::io::socket::get_last_errno())) {
                    if (qb::detail::tls_part(detail::component_of(Derived).transport()).read_wants_write())
                        watch_write_for_read();
                    return detail::suspended_dispatch::returned;
                }
                return detail::suspended_dispatch::failed;
            }
            if (ret == static_cast<std::size_t>(-2)) {
                _system_error = 0;
                _reason       = -3; // Buffer size limit exceeded (DoS protection)
                return detail::suspended_dispatch::failed;
            }
            _bytes_read += ret;
            if (ret != 0)
                _read_paused = static_cast<std::uint8_t>(_read_paused | detail::read_retained);
            // A handshake nothing had watched for -- one the program began on the session itself -- needs the peer's
            // answer: readability, until the read that completes it drops it (below).
            if (!(this->_async_event.events & EV_READ) && transport_needs_read())
                this->_async_event.set(this->_async_event.events | EV_READ);
        }
        suspend_read_interest();
        return detail::suspended_dispatch::served;
    }

protected:
    /**
     * @brief Disposes of resources and finalizes disconnection for the input component.
     * @details This method is called internally when an I/O error occurs or when `disconnect()`
     *          is explicitly initiated. It ensures cleanup happens only once by checking the `_is_disposed` flag.
     *          If `_Derived` implements `on(event::disconnected&&)`, this method is called with the stored `_reason`.
     *          If the component belongs to a server (typically for server-side sessions), it stops the watcher and notifies
     *          the server of the disconnection. Otherwise it stops the watcher, ends the transport
     *          (`detail::end_transport`, Huly QB-1060, QB-1270: closed when the peer's EOF or a read error ended the
     *          connection; given to the thread's loop, which closes it after the peer, when this object did -- at once
     *          after a size guard; a listening socket is kept) and, if `_Derived` implements `on(event::dispose&&)`,
     *          calls that method as a final cleanup hook. A hook that throws is contained and logged
     *          (`detail::run_teardown_hook`): the steps after it still run (Huly QB-256). The base class
     *          (`async::base`) destructor will handle unregistering the `event::io` watcher.
     * @note **Actor Lifecycle Integration:** When used within a `qb::Actor`, this method is called
     *       during the I/O component's cleanup phase. Actors should handle `event::disconnected` to
     *       perform cleanup and potentially call `kill()` if the connection loss requires actor termination.
     *       The `event::dispose` hook is useful for final resource cleanup before the I/O component is destroyed.
     */
    void
    dispose() {
        if (_is_disposed)
            return;
        _is_disposed = true;

        // An acceptor's on(event::disconnected&&) -- the end of its listening socket -- may release the server it is
        // a base of: a frame of the acceptor around the hook, whose mark is read as the hook returns, before anything of
        // the acceptor is. Nothing for any other object.
        [[maybe_unused]] const auto acceptor_frame = detail::acceptor_frame_for(Derived);
        // Who ended the connection, read before the hooks run: a socket refused for good (an error: its loop's kill), or
        // no reason of this object's and a protocol still ok -- the peer's EOF or a read error.
        [[maybe_unused]] const bool ended_by_peer = _system_error != 0 || (!_reason && this->_protocol->ok());

        if constexpr (qb::has_on<_Derived, event::disconnected>) {
            detail::run_teardown_hook("on(event::disconnected)", [this] {
                // Its reason and the error of the call that ended the connection: the system's, or over TLS what TLS
                // recorded -- a handshake that failed, a TLS error, a stream cut without the peer's close_notify,
                // where a call's error is told and only there (`detail::disconnected_of`, Huly QB-1284).
                // No reason and no error: the peer's clean end, as before.
                // A plain transport records nothing: the event is built as it was.
                auto evt = detail::disconnected_of(detail::component_of(Derived).transport(), _reason, _system_error);
                Derived.on(std::move(evt));
            });
            if constexpr (detail::is_acceptor<_Derived>) {
                if (acceptor_frame.destroyed()) [[unlikely]]
                    return; // its destructor stopped the watcher and closed the listening socket, as any destruction does
            }
            // A session whose handler released its server ended with it: the registry told it so as it ended
            // (`detail::server_end_access`) -- its watcher stopped, its transport closed --, and nothing of a server that
            // is gone is read. Its own byte, read as the handler returns: no frame is built in a registry.
            if constexpr (detail::component_t<_Derived>::has_server) {
                if (_is_disposed == detail::ended_with_its_server) [[unlikely]]
                    return;
            }
        }
        // The connection has ended, and the suspension of its reading with it -- once the hook that is told so has
        // returned: it still reads what the reading was (`reading_paused()`), and a suspension it asks for is the dead
        // connection's too. The next connection of a reused object reads.
        _read_paused = detail::read_flowing;

        if constexpr (detail::component_t<_Derived>::has_server) {
            // Stopped first: a session somebody still holds after this must not be dispatched again (Huly QB-1270).
            this->_async_event.stop();
            // The session has ended, whole: its server is told.
            using keys        = detail::registry_key;
            auto      &server = detail::component_of(Derived).server();
            const auto tell   = [](auto &told, auto &&key) noexcept(noexcept(told.disconnected(std::forward<decltype(key)>(key)))) {
                told.disconnected(std::forward<decltype(key)>(key));
            };
            if constexpr (requires { keys::at_its_end(server, Derived); })
                keys::tell_its_end(server, Derived, keys::at_its_end(server, Derived), tell); // by its key there
            else
                keys::tell_its_end(server, Derived, Derived.id(), tell); // no component of qb's on this base has a server: the class is its own
        } else {
            this->_async_event.stop();
            detail::end_transport(detail::component_of(Derived).transport(), ended_by_peer, true,
                                  detail::close_bound(detail::resets_input_per_read<_Derived>, _reason, detail::default_linger),
                                  std::exchange(_nonblocking, false));
            if constexpr (qb::has_on<_Derived, event::dispose>) {
                detail::run_teardown_hook("on(event::dispose)", [this] {
                    auto evt__dispose = event::dispose{};
                    Derived.on(std::move(evt__dispose));
                });
            }
        }
    }

    /**
     * @brief Resets internal disconnection state so the component can be reused.
     *
     * After `dispose()` sets `_is_disposed = true`, subsequent calls to `dispose()`
     * are no-ops, preventing `on(disconnected)` from firing on the next connection drop.
     * Call this before restarting I/O on the same object (e.g. for auto-reconnect) to
     * restore a clean slate identical to the freshly-constructed state -- the dispatch flag
     * aside, which is the read pass's own: a handler that resets its component is still under one.
     *
     * @pre The old async event must be stopped and the old transport socket closed
     *      before calling this — typically done from within the reconnect setup path.
     */
    void
    reset_io_state() noexcept {
        // Not the dispatch flag: it is the read pass's own, and a handler that resets its component is still
        // under one (Huly QB-1278).
        _is_disposed  = detail::started_again<detail::component_t<_Derived>::has_server>(_is_disposed);
        _read_paused  = detail::read_flowing;
        _reason       = 0;
        _system_error = 0;
    }
};

/**
 * @class output
 * @ingroup Async
 * @brief CRTP base class for managing asynchronous output operations.
 *
 * This template class provides functionality for asynchronous output. It uses an `event::io`
 * watcher to monitor a file descriptor for write readiness. Data to be sent is buffered
 * and then written to the transport (provided by the component's `transport()`) when ready.
 *
 * @note **Thread Safety:** This class and all its derived instances are designed for
 *       single-threaded use within a VirtualCore. All methods are called sequentially
 *       in the same thread. No synchronization is required for internal state as long
 *       as the object is not shared between threads.
 *
 * @tparam _Derived The derived class type (CRTP pattern) that provides the transport
 *                  and handles I/O events like `eos` (end of stream) or `pending_write`.
 */
template <typename _Derived>
class output : public base<output<_Derived>, event::io> {
    friend struct detail::class_operations;
    /// As `io<>`'s two.
    template <typename T>
    [[nodiscard]] QB_GNU_ALWAYS_INLINE static std::size_t
    qb_write_cap(T &object) {
        return static_cast<std::size_t>(detail::asked<detail::operation::max_write_buffer_size>(object).max_write_buffer_size());
    }
    template <typename T>
    [[nodiscard]] static constexpr bool
    qb_names_its_write_cap() noexcept {
        using transport = std::remove_reference_t<decltype(detail::datagram_transport(detail::component_of(std::declval<T &>())))>;
        if constexpr (requires { typename std::type_identity_t<decltype(&T::max_write_buffer_size)>; })
            return detail::class_operations::answered<detail::operation::max_write_buffer_size, T>()
                   && !detail::given_by<decltype(&T::max_write_buffer_size), transport>;
        else // a template, an overload set
            return detail::class_operations::answered<detail::operation::max_write_buffer_size, T>();
    }
    /// As `io<>`'s: one `write()`, with this base's access.
    template <typename T>
    QB_GNU_ALWAYS_INLINE static auto
    qb_write(T &object) noexcept(noexcept(detail::octets_written(detail::component_for_write(object).write()))) {
        return detail::octets_written(detail::component_for_write(object).write());
    }
    friend struct detail::write_pass_access;
    [[nodiscard]] static std::size_t
    qb_queued(_Derived &object) noexcept {
        return static_cast<std::size_t>(detail::asked<detail::operation::pending_write>(object).pendingWrite());
    }
    friend std::type_identity<output>
    qb_part_found(qb::detail::part_tag<output>, const volatile void *) {
        return {};
    }
    friend struct detail::server_end_access; // a registry that ends tells the sessions somebody else still owns
    using base_t                 = base<output<_Derived>, event::io>;
    unsigned char _is_disposed   = 0;     /**< `dispose()` ran: once. `detail::ended_with_its_server`: a session's server ended. */
    bool          _stopped       = false; /**< `stop()` called and no `start()` since: a publish starts nothing. */
    bool          _nonblocking   = false; /**< start() made the descriptor non-blocking: its end sets no mode (Huly QB-1284). */
    bool          _tls_step      = false; /**< TLS: writability is watched for a step the peer asked for: no eos (Huly QB-1284). */
    int           _reason        = 0;     /**< Stores the reason for disconnection if initiated by `disconnect()`. */
    int           _system_error  = 0;     /**< Stores the system error code (errno) if an I/O error occurred. */
    std::size_t   _bytes_written = 0;     /**< Total number of bytes written to the transport. */

    /// A datagram's admission and its end (Huly QB-1284).
    friend detail::datagram_builder<output, _Derived>;
    friend detail::datagram_builder<output, _Derived, true>;

public:
    using base_io_t                        = output<_Derived>; /**< Base I/O type alias for CRTP. */
    constexpr static const bool has_server = false;            /**< Indicates this component is not inherently a server. */

    /**
     * @brief Default constructor.
     */
    output() = default;

    /**
     * @brief Deleted copy constructor to prevent unintended copying of I/O state and resources.
     */
    output(output const &) = delete;

    /**
     * @brief Destructor.
     * @details The base class destructor will handle unregistering the `event::io` watcher.
     */
    ~output() = default;

    /**
     * @brief Starts asynchronous output operations.
     * @details Sets the component's transport to non-blocking mode
     *          and starts the `event::io` watcher to listen for write events (`EV_WRITE`).
     *          Resets any previous disconnection reason (`_reason = 0`) and system error (`_system_error = 0`).
     *          Where the system refuses that mode nothing is read or written, and the loop's next dispatch ends the component
     *          with the error of the refusal (Huly QB-1414).
     *
     * @note **Usage:** This method should be called after setting up the transport (e.g., after `connect()` or `accept()`).
     *       Once started, the component will automatically write buffered data (added via `publish()` or `operator<<`)
     *       to the transport when it becomes writable.
     *
     * @note **Actor Integration:** When used within a `qb::Actor`, this is typically called in `onInit()` or after
     *       establishing a connection. The component will then automatically trigger `on(event::io&)` events
     *       for write readiness, which are handled by the derived class's event handlers.
     *
     * @note **Example Usage:**
     * @code
     * class MyClient : public qb::Actor, public qb::io::use<MyClient>::tcp::client<> {
     * public:
     *   using Protocol = qb::protocol::text::command<MyClient>; // a line of text per message
     *   void on(Protocol::message &&) {}
     *
     *   qb::io::async::task<bool> onInit() override {
     *     // Connect to server
     *     if (this->transport().connect_v4("127.0.0.1", 8080) < 0) {
     *       co_return false;
     *     }
     *     this->start(); // Start writing data
     *     // Send initial message
     *     *this << "Hello, server!" << Protocol::end;
     *     co_return true;
     *   }
     * };
     * @endcode
     */
    void
    start() noexcept {
        // See input::start(): arming ev::io on an invalid fd is a release-mode OOB write into
        // anfds[-1]. Skip when the transport is not open (e.g. start() before connect).
        if (unlikely(detail::component_of(Derived).transport().native_handle() == qb::io::invalid_socket))
            return;
        _is_disposed  = detail::started_again<detail::component_t<_Derived>::has_server>(_is_disposed);
        _stopped      = false;
        _reason       = 0;
        _system_error = 0;
        write_pass_asked();
        if constexpr (detail::answers_what_it_took<_Derived>)
            detail::output_access::seal(Derived); // what was built before this start leaves alone (Huly QB-1284)
        if (!detail::made_nonblocking(detail::component_of(Derived).transport())) [[unlikely]]
            return detail::end_refused_start(this->_async_event, _system_error);
        _nonblocking = true; // what the end of its transport knows (detail::end_transport): no second call
        this->_async_event.start(detail::component_of(Derived).transport().native_handle(), EV_WRITE);
        if constexpr (detail::asks_write_passes<_Derived>) {
            if (detail::datagram_transport(Derived).head_writes_on()) // queued before this start: no writability may come for it
                detail::ask_write_pass(Derived, this->_async_event);
        }
    }

    /**
     * @brief Ensures the I/O watcher is listening for write events (`EV_WRITE`).
     * @details If the internal `event::io` watcher (from the `base` class) is not currently set to listen for `EV_WRITE`,
     *          this method reconfigures and restarts it to include `EV_WRITE` in its watched events. A datagram object
     *          whose queue's head writes on (`transport::udp::head_writes_on()`) also asks its loop for one write pass
     *          at its next iteration: Linux may never report its socket writable (Huly QB-1284).
     */
    void
    ready_to_write() noexcept {
        watch_writability();
        write_pass_asked();
        if constexpr (detail::asks_write_passes<_Derived>) {
            if (detail::datagram_transport(Derived).head_writes_on())
                detail::ask_write_pass(Derived, this->_async_event);
        }
    }

    /**
     * @brief Checks if the output component is currently listening for write events.
     * @return true if `EV_WRITE` is set in the event watcher, false otherwise: `stop()` and `disconnect()` leave it as it is.
     *
     * @note **Usage:** This method can be used to check the current state of the output component
     *       without modifying it. It's useful for debugging, logging, or conditional logic.
     *
     * @note **Example Usage:**
     * @code
     * if (this->is_writing()) {
     *   QB_LOG_DEBUG("Output component is actively writing");
     * } else {
     *   QB_LOG_DEBUG("Output component is not writing (nothing is left to write)");
     * }
     * @endcode
     */
    [[nodiscard]] bool
    is_writing() const noexcept {
        return (this->_async_event.events & EV_WRITE) != 0;
    }

    /**
     * @brief Checks if the output component is connected and ready for operations.
     * @return true if not disposed and no disconnection reason is set, false otherwise.
     *
     * @note **Usage:** This method indicates whether the component is in a valid operational state.
     *       A component is considered connected if it hasn't been disposed and no disconnection
     *       has been initiated (either explicitly via `disconnect()` or due to an error).
     *
     * @note **Example Usage:**
     * @code
     * if (this->is_connected()) {
     *   // Safe to publish data
     *   *this << "Hello, server!" << Protocol::end;
     * } else {
     *   QB_LOG_WARN("Component is disconnected, cannot send data");
     * }
     * @endcode
     *
     * @note This method does not check the underlying transport state (e.g., socket validity).
     *       It only checks the internal state flags. The component may still be in the process
     *       of disconnecting even if this returns true momentarily.
     */
    [[nodiscard]] bool
    is_connected() const noexcept {
        return !_is_disposed && _reason == 0;
    }

    /**
     * @brief Checks if there is pending data to be written to the output buffer.
     * @return true if there is data in the output buffer waiting to be sent, false otherwise.
     *
     * @note **Usage:** This method checks if there is buffered data that has not yet been written
     *       to the underlying transport. This is useful for determining if the output buffer
     *       is empty or if there is data waiting to be flushed.
     *
     * @note **Example Usage:**
     * @code
     * *this << "Message 1" << Protocol::end;
     * *this << "Message 2" << Protocol::end;
     *
     * if (this->has_pending_data()) {
     *   QB_LOG_DEBUG("Output buffer contains " << this->out().size() << " bytes waiting to be sent");
     *   // The data will be written automatically when the transport becomes writable
     * } else {
     *   QB_LOG_DEBUG("All data has been written to the transport");
     * }
     * @endcode
     */
    [[nodiscard]] bool
    has_pending_data() const noexcept {
        return detail::asked<detail::operation::pending_write>(static_cast<_Derived const &>(*this)).pendingWrite() > 0;
    }

    /**
     * @brief Gets the disconnection reason code.
     * @return The reason code for disconnection. Returns `0` if no disconnection has been initiated.
     *
     * @note **Usage:** This method returns the reason code that was set via `disconnect()` or
     *       automatically set by the framework when an error occurs. Common values:
     *       - `0`: No disconnection initiated (normal state)
     *       - `1`: User-initiated disconnect
     *       - `> 0`: Reserved for application-specific use (e.g., `qbm-http` uses 0-5)
     *       - `-1`: Protocol error (automatic, from qb-io)
     *       - `-2`: Message too large (DoS protection, automatic)
     *       - `-3`: Buffer size limit exceeded (DoS protection, automatic)
     *       - `-4`: One of its handlers threw (`handler_error`, automatic, Huly QB-1283)
     *
     * @note **Example Usage:**
     * @code
     * if (this->disconnection_reason() != 0) {
     *   QB_LOG_WARN("Disconnection reason: " << this->disconnection_reason());
     * }
     * @endcode
     */
    [[nodiscard]] int
    disconnection_reason() const noexcept {
        return _reason;
    }

    /**
     * @brief Gets the system error code from the last I/O operation.
     * @return The error kept as the error of the call that ended the connection: the system's (errno), or after a TLS
     *         failure the TLS marker, `qb::io::ssl::failure_marker` -- no system error to read in `std::system_category()`.
     *
     * @note **Usage:** a number for diagnostics, `0` when none. What ended the connection is the event's `error_code` --
     *       the system's error, or what TLS recorded (`transport().tls_failure()`, readable after the end) --: read it there.
     *
     * @note **Example Usage:**
     * @code
     * void on(qb::io::async::event::disconnected &&event) {
     *   if (event.error_code) // the system's error, or what TLS recorded; its text, OpenSSL's reason
     *     QB_LOG_WARN("Connection lost: " << event.error_code.message() << ' ' << event.message);
     * }
     * @endcode
     */
    [[nodiscard]] int
    system_error() const noexcept {
        return _system_error;
    }

    /**
     * @brief Stops I/O operations without triggering disconnection cleanup.
     * @details Stops the event watcher and pauses all I/O operations, but does not call `dispose()`
     *          or trigger `event::disconnected`. This allows the component to be restarted later
     *          via `start()` without going through the full disconnection/reconnection cycle.
     *
     * @note **Usage:** This method is useful for temporarily pausing I/O operations (e.g., during
     *       maintenance, rate limiting, or when waiting for external conditions). Unlike `disconnect()`,
     *       this does not mark the component as disposed, so it can be resumed by calling `start()` again.
     *
     * @note **Example Usage:**
     * @code
     * // Temporarily pause writing
     * this->stop();
     *
     * // Later, resume operations
     * this->start();
     * @endcode
     *
     * @note **Difference from `disconnect()`:** `disconnect()` initiates a full cleanup cycle
     *       and triggers `event::disconnected`, while `stop()` only pauses operations and can be resumed.
     *       The write pass a datagram object asked of its loop is dropped with the watcher: `start()` asks again.
     *       What is published to a stopped component is queued, and leaves at its `start()`: a publish, and
     *       `ready_to_write()`, start nothing -- they STARTED the watcher again for writability, and a stopped
     *       component wrote (Huly QB-1284: "nothing of a stopped object stays on its loop").
     */
    void
    stop() noexcept {
        if constexpr (detail::asks_write_passes<_Derived>)
            detail::withdraw_write_pass(Derived); // nothing of a stopped object stays on its loop
        _stopped = true;
        this->_async_event.stop();
    }

    /**
     * @brief Gets the total number of bytes written to the transport.
     * @return The cumulative count of bytes written since the component was created.
     *
     * @note **Usage:** This counter is incremented each time data is successfully written to the transport.
     *       It's useful for monitoring, statistics, and debugging purposes.
     *
     * @note **Example Usage:**
     * @code
     * std::size_t total_written = this->bytes_written();
     * QB_LOG_INFO("Total bytes written: " << total_written);
     * @endcode
     */
    [[nodiscard]] std::size_t
    bytes_written() const noexcept {
        return _bytes_written;
    }

    /**
     * @brief Publishes data to the output buffer and ensures write readiness.
     * @tparam _Args Variadic template arguments for the data to be published.
     * @param args Data arguments to stream into the component's `out()` buffer (typically a `qb::allocator::pipe<char>`).
     * @return A reference to the component's `out()` buffer after the data has been added: the RAW buffer,
     *         which admits nothing (no write-buffer cap, no disconnection check) -- chain with
     *         `operator<<`, or pass every operand to this one call.
     * @details Calls `ready_to_write()` to ensure the event loop is monitoring for write readiness,
     *          then streams all `args` into the output buffer provided by the component's `out()`, named ONCE a publish at
     *          most, and for none that is refused (Huly QB-1284; `detail::output_access`). A STREAM
     *          component's: a datagram component (`transport::udp`) has the overload below, which returns the datagram.
     *
     *          The write-buffer cap ends the component (`buffer_overflow`) on every transport, wherever the cap is
     *          met: a queue already at it, a stream's operands that pass it, and on a datagram transport each operand
     *          its queue has no room for and the record a publish with no operand would begin past it -- refused,
     *          nothing queued for it; until 3.4 the component stayed connected there, and every publish after it was
     *          refused the same, in silence (Huly QB-1284). A stream transport's operands are
     *          appended in order: one that throws leaves those before it in the buffer -- qb's own `qb::json` is put
     *          whole or not at all.
     */
    template <typename... _Args>
    inline auto &
    publish(_Args &&...args) {
        if (unlikely(_is_disposed || _reason))
            return detail::output_access::as_it_stands(Derived); // refused: nothing is begun for it
        const auto max_write = qb_write_cap(Derived);
        if (unlikely(max_write != static_cast<std::size_t>(-1)
                     && detail::asked<detail::operation::pending_write>(Derived).pendingWrite() >= max_write)) {
            _system_error = 0;
            disconnect(event::disconnect_reason::buffer_overflow);
            return detail::output_access::as_it_stands(Derived); // refused too
        }

        watch_writability();
        if constexpr (sizeof...(_Args) == 0)
            write_pass_asked();
        // The one `out()` of this publish: the operands are appended to what it returns, and that is what is
        // returned.
        auto &queue = detail::asked<detail::operation::out>(Derived).out();
        if constexpr (sizeof...(_Args)) {
            const auto before = detail::asked<detail::operation::pending_write>(Derived).pendingWrite();
            (queue << ... << std::forward<_Args>(args));
            const auto after = detail::asked<detail::operation::pending_write>(Derived).pendingWrite();
            if (unlikely(max_write != static_cast<std::size_t>(-1) && after > max_write)) {
                // Best-effort rollback of the just-appended tail to keep the
                // write buffer bounded even when callers stream without
                // checking publish(char*, size) return codes.
                const auto added    = after - before;
                const auto overflow = after - max_write;
                if constexpr (requires { queue.free_back(std::size_t{}); }) {
                    if (overflow <= added)
                        queue.free_back(overflow);
                }
                _system_error = 0;
                disconnect(event::disconnect_reason::buffer_overflow);
            }
        }
        return queue;
    }

    /**
     * @brief Publishes ONE DATAGRAM on a datagram transport (`transport::udp`): what this call and the `<<` chained to
     *        what it returns append (Huly QB-1284, `detail::datagram_builder`).
     * @tparam _Args The datagram's operands, in order; none BEGINS a datagram -- alone, `publish();` queues an empty
     *         one -- for what is chained: `publish() << a << b`. Two arguments that read as the transport's
     *         `publish(data, size)` -- a pointer to `char` and an integer that is no character type nor `bool` -- are
     *         refused at compile time (below).
     * @return The datagram as it is being built, a prvalue that ends with the full expression -- or with the scope of
     *         the name it is bound to, `auto &&d = publish() << a;` included --: chain `<<` to it. `auto &&d =
     *         publish();` or `auto d = publish();` holds it by name (`d << a; d << b;`); `const auto &d` holds it too,
     *         takes no `<<` and delays its end to that scope's end; `auto &d` does not compile. Since 3.4 it is no
     *         longer the raw output; its `<<` admits every operand as this call does the first.
     * @note The transport declares a `publish` too. In a class over this base AND the transport the name alone is found
     *       in both: bring this one into the class -- `using qb::io::async::output<Mine>::publish;`, as
     *       `async::udp::server` / `client` bring `io<>`'s -- or publish with `*this << a`, which is this base's alone.
     * @details A DATAGRAM is what ONE publish expression appends -- `*this << a << b << end;`, `publish(a, b) << c;`,
     *          `publish() << a << b;` -- or one builder held by name during its lifetime, while nothing else touches
     *          the component's datagram (another expression or builder, `publish_to()`, another destination, a
     *          `write()` seal it; a raw `out()` append goes into it): two statements, two events, two handlers publish
     *          two datagrams, whatever the loop does between them. It begins with the expression, sealing whatever was
     *          open (a raw `out()` build, a datagram that something interrupted: the loop is asked to write it), and it
     *          ends with it. It leaves whole or not at all: an operand refused -- past `MaxDatagramSize`, past the
     *          write-buffer cap, or once the component ends -- or a throw -- an operand's own, or anything that unwinds
     *          the expression or the builder's scope, `*this << a << f()` with `f()` throwing -- cuts it, and the
     *          operands after a refusal in it are refused (`EMSGSIZE` for the transport's refusals). Nothing else is
     *          touched: the datagrams before it are complete and leave. A refusal for the cap ends the component
     *          (`buffer_overflow`), for every operand of the expression; past `MaxDatagramSize` it goes on; a throw
     *          propagates, the datagram cut. The loop is asked for writability for what the expression took and is
     *          still queued -- what a seal not its own (`publish_to()`, another destination) completed of it before a
     *          cut included --, never for a datagram it cut nor for an empty queue -- no write pass, no `event::eos`
     *          for those --, nor of a component that is ending. The expression must not contain a `co_await`, nor an
     *          operand that runs the loop (a nested `run()`, qbm-redis's `Redis::await()`): the datagram may be split
     *          where the loop ran -- the head leaves alone --, and a coroutine frame destroyed at that suspension ends
     *          it as a normal end, the head leaving, unless another exception unwinds then, which cuts it (the
     *          component must outlive the frame); a build without NDEBUG asserts the rule at each operand and at a
     *          normal end, a debug aid keyed on the loop's passes -- under a `VirtualCore` the same misuse may stop
     *          one run and pass another (`detail::datagram_builder`). Await into a local first: `auto v = co_await
     *          f(); *this << a << v;` -- on an object that also reads (`io<>`), whose every read that delivers makes
     *          its sender the destination, save the source before the await and set it again after
     *          (`io<>::publish()`). Batching several messages into one datagram is explicit -- one expression,
     *          `publish(a, b, c)`, or a named builder --; one datagram a message is any statement of its own.
     *          The transport's `publish_to()` and `publish(data, size)`, and a raw `out()` build, queue a
     *          datagram of their own and ask NOTHING of the loop, as before 3.4: `ready_to_write()` after them sends
     *          it -- an expression after them asks only for what it takes itself, and for a raw build only when it
     *          finds it open; in the handler of a message of an `io<>`, the dispatch's write half sends every datagram
     *          the handler queued. Until 3.4 a datagram had no rule for its end (the CHANGELOG).
     */
    template <typename... _Args>
    requires detail::answers_what_it_took<_Derived>
    detail::datagram_builder<output, _Derived>
    publish(_Args &&...args) {
        return detail::datagram_builder<output, _Derived>::of(*this, std::forward<_Args>(args)...);
    }

    /**
     * @brief REFUSED at compile time on a datagram component: two arguments that read as the transport's `publish(data,
     *        size)` -- a pointer to `char` and an integer that is no character type nor `bool`
     *        (`detail::reads_as_data_and_size`; Huly QB-1284).
     * @details Through this base the pair would be a datagram of two OPERANDS -- `publish("abc", 3)` the four octets
     *          "abc3" --, never `size` octets at `data`: where a class brings this `publish` into its own scope (`using
     *          output<...>::publish;`), as `async::udp::server` / `client` bring `io<>`'s, a call meant for the
     *          transport's would compile, and send something else. Say which is meant:
     *          `qb::io::transport::udp::publish(data, size)` for the octets -- spelled from `qb::`: the name before a
     *          `::` is looked up among namespaces and types alone, so `transport::udp` names the transport only where
     *          `qb::io` is in scope, inside it or behind a `using namespace qb::io;` (the member function
     *          `transport()` is no part of that lookup) -- (it asks nothing of the loop: `ready_to_write()` after it
     *          outside a message's dispatch), `publish() << text << number` or `*this << text << number` for the two
     *          operands. A
     *          text and a CHARACTER, or a `bool` -- `publish("PONG", Protocol::end)`, `publish(text.c_str(), '\n')`,
     *          `publish("on=", true)` -- read as no count: two operands, as on a stream component.
     *          A stream component compiles what it did.
     */
    template <typename _Data, typename _Size>
    requires(detail::answers_what_it_took<_Derived> && detail::reads_as_data_and_size<_Data, _Size>)
    void publish(_Data &&, _Size &&) = delete;

    /**
     * @brief Publishes one operand and returns the component, so that EVERY operand of a chain
     *        `*this << a << b` passes the admission `publish()` applies to the first: the write-buffer
     *        cap, and nothing appended once the component is disconnecting (Huly QB-292).
     * @return The component (it returned the raw output buffer before 3.3, which let every operand
     *         after the first bypass both checks). A STREAM component's: a datagram component has the overload below.
     */
    template <typename T>
    _Derived &
    operator<<(T &&data) {
        publish(std::forward<T>(data));
        return Derived;
    }

    /**
     * @brief Begins ONE DATAGRAM with `data` on a datagram transport (`transport::udp`): `*this << a << b << end;` is
     *        one datagram, whole or not at all, the admission applied to every operand (Huly QB-1284).
     *        The expression must not contain a `co_await`, nor an operand that runs the loop (`publish()` above).
     * @return The datagram as it is being built, which ends with the full expression (`publish()` above): no longer
     *         the component, since 3.4. `auto &&r = *this << x;` and `auto r = *this << x;` hold it by name, `const
     *         auto &r` too (no `<<`, its end delayed to that scope's end), past a second `<<` as well; `auto &r` does
     *         not compile: write `auto &&r`. An operand is taken by the datagram's
     *         own `<<`, which the transport's pipe writes. An application's free `operator<<` TEMPLATE over its stream
     *         receives this component for a const operand that comes first -- `return s << a << b;` is one datagram, a
     *         body of statements one a statement -- and the datagram for one anywhere else, in `publish()` included:
     *         either body then stays in it. A NON-const operand of such a template that comes first is ambiguous for
     *         clang, clang-cl and MSVC, and g++ takes it with a warning: pass it const. An application's `operator<<`
     *         for the component's own CLASS takes the first operand alone: past it such an operand is refused at compile
     *         time (give the datagram its text). A derived class's `operator<<` that forwards to this one
     *         publishes a datagram an operand (CHANGELOG 3.4).
     */
    template <typename T>
    requires detail::answers_what_it_took<_Derived>
    QB_GNU_ALWAYS_INLINE detail::datagram_builder<output, _Derived, true>
                         operator<<(T &&data) {
        return detail::datagram_builder<output, _Derived, true>::of(*this, std::forward<T>(data));
    }

    /**
     * @brief Initiates a graceful disconnection of the output component.
     * @param reason An optional integer code indicating the reason for disconnection.
     *                Defaults to `1` for user-initiated disconnection. Common values:
     *                - `0`: Normal shutdown (peer closed connection)
     *                - `1`: User-initiated disconnect
     *                - `> 0`: Reserved for application-specific use (e.g., `qbm-http` uses 0-5)
     *                - `-1`: Protocol error (automatic, from qb-io)
     *                - `-2`: Message too large (DoS protection, automatic)
     *                - `-3`: Buffer size limit exceeded (DoS protection, automatic)
     *                - `-4`: One of its handlers threw (`handler_error`, automatic, Huly QB-1283)
     * @details Sets an internal flag (`_reason`) and feeds an `EV_UNDEF` event to the listener.
     *          This typically causes the `on(event::io&)` handler to enter its error path,
     *          leading to the invocation of `dispose()` for cleanup.
     *
     * @note **Actor Integration:** When used within a `qb::Actor`, calling `disconnect()` will trigger
     *       `on(event::disconnected&&)` if implemented, allowing the actor to handle the disconnection
     *       gracefully (e.g., attempt reconnection, notify other actors, or call `kill()`).
     *
     * @note This method is safe to call multiple times; subsequent calls will update the reason code
     *       but the disconnection process will only occur once.
     *
     * @note **Reason `0` caveat.** Explicit `disconnect(0)` is remapped to
     *       `disconnect_reason::user_initiated` because `_reason == 0` is the internal
     *       sentinel for "not disconnecting". Use the `disconnect(disconnect_reason)`
     *       overload for the strongly-typed path.
     */
    void
    disconnect(int reason = 1) noexcept {
        _reason = reason ? reason : static_cast<int>(event::disconnect_reason::user_initiated);
        detail::feed_own_watcher(this->_async_event, EV_UNDEF); // dropped after the thread's loop (Huly QB-1246)
    }

    /**
     * @brief Strongly-typed overload accepting a `disconnect_reason` enum value.
     */
    void
    disconnect(event::disconnect_reason reason) noexcept {
        disconnect(static_cast<int>(reason));
    }

private:
    friend class listener::RegisteredKernelEvent<event::io, output>;

    /**
     * @brief Internal I/O event handler, called by the listener when `event::io` triggers for write readiness.
     * @param event The `event::io` that was triggered. `event._revents` indicates if `EV_WRITE` is set.
     * @details
     * This is the core logic for sending buffered data.
     * If not disconnected (`_reason` is 0) and `EV_WRITE` is set in `event._revents`:
     * 1. Attempts to write data from the output buffer via `_Derived::write()`.
     * 2. If an OS-level write error occurs (write returns < 0), calls `dispose()`.
     * 3. If all pending data is written (`_Derived::pendingWrite()` returns 0), the `event::io` watcher is
     *    typically set to `EV_NONE` (to stop listening for write readiness until more data is published),
     *    and `_Derived::on(event::eos&&)` is triggered if implemented by the derived class.
     * 4. If data is still pending in the output buffer after the write attempt, `_Derived::on(event::pending_write&&)`
     *    is triggered if implemented, indicating how many bytes remain.
     * If `_reason` is set (due to a `disconnect()` call) or other unhandled conditions occur, it calls `dispose()`.
     * Over TLS (Huly QB-1270): output OpenSSL takes none of while it waits for the peer (`write_wants_read()`: a
     * handshake message to read first) waits for readability, and the write is made again when it comes -- not for
     * writability, which a connected socket keeps, and which woke the loop on every pass until the peer answered.
     */
    void
    on(event::io const &event) {
        // Keep a strong reference for the entire handler: dispose() invokes
        // Derived.on(event::disconnected) which may release the last
        // shared_ptr to *this; without this guard, the post-on(disconnected)
        // statements in dispose() (`_async_event.stop()`, `Derived.on(dispose)`)
        // would dereference freed memory. See the equivalent guard in io::on.
        std::shared_ptr<void> _self_guard;
        if constexpr (qb::has_shared_from_this<_Derived>) {
            try {
                _self_guard = Derived.shared_from_this();
            } catch (std::bad_weak_ptr const &) {
            }
        } else if constexpr (requires { detail::component_of(Derived).shared(); }) {
            _self_guard = detail::component_of(Derived).shared();
        }

        if (_reason)
            goto error;

        if (likely(event._revents & EV_WRITE)) {
            if ((event._revents & EV_ERROR)
                && detail::killed_with_nothing_queued(event._revents, detail::asked<detail::operation::pending_write>(Derived).pendingWrite()))
                [[unlikely]]
                goto dispatched; // the loop's kill, nothing queued: no write, no `eos` for it
            {
                auto ret = qb_write(Derived);
                if constexpr (detail::built_on_the_datagram_transport<_Derived>) {
                    // A datagram the system refused for itself, retired by the transport (Huly QB-1284): written as nothing, the queue goes on.
                    if (unlikely(ret == qb::io::ErrDatagramDropped))
                        ret = 0;
                    // What is queued behind it: written on, in this pass.
                    if (unlikely(ret >= 0 && detail::asked<detail::operation::pending_write>(Derived).pendingWrite() != 0))
                        ret = detail::write_on<base_io_t>(Derived, this->_async_event, ret, _bytes_written);
                }
                // A TLS write that took nothing is looked at here too, in the same test (Huly QB-1270).
                if (unlikely(ret < (detail::tls_io<_Derived> ? 1 : 0))) {
                    if constexpr (detail::tls_io<_Derived>) {
                        if (ret == 0 && detail::asked<detail::operation::pending_write>(Derived).pendingWrite()
                            && qb::detail::tls_part(detail::component_of(Derived).transport()).write_wants_read()) {
                            wait_read_for_write();
                            goto dispatched;
                        }
                    }
                    if constexpr (detail::steps_handshake<_Derived>) {
                        if (ret == 0 && !detail::asked<detail::operation::pending_write>(Derived).pendingWrite()
                            && qb::detail::tls_part(detail::component_of(Derived).transport()).handshaking()) {
                            if (!step_handshake(true))
                                goto error;
                            goto dispatched;
                        }
                    }
                    if (ret < 0) {
                        if (qb::io::socket::not_send_error(qb::io::socket::get_last_errno())) {
                            // Writability alone, never `ready_to_write()`: a datagram kept for a would-block asks its
                            // loop for no pass at its next iteration -- it would come back at every one (Huly
                            // QB-1284) --, and for a later try when its head writes on: no writability may come for
                            // it, and the peers that filled the buffer may have read by then.
                            watch_writability();
                            if constexpr (detail::asks_write_passes<_Derived>) {
                                if (detail::datagram_transport(Derived).head_writes_on())
                                    detail::ask_write_pass(Derived, this->_async_event, true);
                            }
                            goto dispatched;
                        }
                        goto error;
                    }
                }
                if (likely(ret > 0))
                    _bytes_written += static_cast<std::size_t>(ret);
            }

            if (!detail::asked<detail::operation::pending_write>(Derived).pendingWrite()) {
                this->_async_event.set(EV_NONE);
                if constexpr (qb::has_on<_Derived, event::eos>) {
                    // A throw ends a connection (`handler_error`), as from every other frame; a datagram object goes on (Huly QB-1283).
                    detail::run_session_handler<detail::after_throw_of<_Derived>>(*this, "on(event::eos)", [this] {
                        auto evt__eos = event::eos{};
                        Derived.on(std::move(evt__eos));
                    });
                }
            } else if constexpr (qb::has_on<_Derived, event::pending_write>) {
                detail::run_session_handler<detail::after_throw_of<_Derived>>(*this, "on(event::pending_write)", [this] {
                    auto evt__pending_write = event::pending_write{detail::asked<detail::operation::pending_write>(Derived).pendingWrite()};
                    Derived.on(std::move(evt__pending_write));
                });
            }
            goto dispatched;
        }
        if constexpr (detail::tls_io<_Derived>) {
            if (event._revents & EV_READ) {
                if constexpr (detail::steps_handshake<_Derived>) {
                    if (!detail::asked<detail::operation::pending_write>(Derived).pendingWrite()) { // asked by a handshake, nothing queued
                        if (!step_handshake(false))
                            goto error;
                        goto dispatched;
                    }
                }
                write_after_read(); // readability, asked by a write that waited for the peer: OpenSSL reads it there
                goto dispatched;
            }
        }
        goto error;
    dispatched:
        if constexpr (detail::declares_one_of<_Derived, event::eos, event::pending_write>) {
            // A handler closed the transport: the object ends here, or it was let go, and its pass with it (Huly QB-1424).
            if (lost_its_transport()) [[unlikely]] {
                if constexpr (detail::timeout_of_two_io_bases<_Derived>)
                    detail::closed_by_a_handler::after(Derived); // its other base has no transport either
                if (!ends_by_its_own_close())
                    return;
                goto error;
            }
        }
        if (!detail::killed_by_its_loop(this->_async_event._revents)) [[likely]] // the watcher's own: nothing kept live
            return;
        _system_error = detail::set_killed_error_of(Derived); // every exit, after the write: the socket refused for good
    error:
        // No Windows would-block exemption (Huly QB-294): a genuine would-block goes to `dispatched:` on
        // not_send_error(), against the same last error; a write that failed reports its own error, a watcher its
        // loop killed what set_killed_error() set, every other path a reason -- a WSAEWOULDBLOCK seen here could only
        // be a stale one, and honouring it left the component undisposed.
        if (_system_error == 0 && (!_reason || detail::killed_by_its_loop(this->_async_event._revents))) // a kill under a reason: its error too
            _system_error = _reason ? detail::set_killed_error_of(Derived) : qb::io::socket::get_last_errno();
        dispose();
    }

private:
    /**
     * @brief Whether this object has no transport any more: a handler that has just returned closed it -- `close()`,
     *        `transport().close()` --, or handed it over (Huly QB-1424).
     * @details The one question of a dispatch, asked where a handler returned to it, before anything else of the pass: the
     *          number the descriptor had is the system's, which may have given it to another object already. Nothing more is
     *          read, written, dispatched or asked of the loop then: the pass goes to `closed:`.
     */
    [[nodiscard]] QB_GNU_ALWAYS_INLINE bool
    lost_its_transport() noexcept {
        if constexpr (requires { detail::component_of(Derived).transport().native_handle() == qb::io::invalid_socket; })
            return detail::component_of(Derived).transport().native_handle() == qb::io::invalid_socket;
        else
            return false;
    }

    /// Whether an object that lost its transport ends there, as `disconnect()` ends it: with the reason it was given,
    /// `user_initiated` otherwise, and no error. Not one that was stopped, or whose transport was handed over -- a session
    /// taken out of its server --: it is told nothing, as by `stop()`.
    [[nodiscard]] bool
    ends_by_its_own_close() noexcept {
        return detail::ends_by_its_own_close(this->_async_event, _is_disposed, _reason, _system_error);
    }
    friend struct detail::closed_by_a_handler; // the same question, asked from outside a dispatch of this base

    /// Writability watched, the watcher started for it if it was not: what `ready_to_write()` does, less the write pass
    /// a datagram object may ask of its loop there. Not for a component that is stopped: its `start()` watches
    /// writability for what was queued meanwhile (Huly QB-1284) -- one that was never started is, as
    /// before (what it published before its `start()` leaves when the system reports writability). The test is on
    /// the branch that starts the watcher alone: a stream object's publish that takes it executes seven
    /// instructions more (of 234: callgrind, g++ 14 -O3); one that finds writability watched never reaches it.
    void
    watch_writability() noexcept {
        if (!(this->_async_event.events & EV_WRITE)) {
            if (unlikely(_stopped || detail::component_of(Derived).transport().native_handle() == qb::io::invalid_socket))
                return; // stopped: start() arms it; an invalid fd: never arm ev::io there (release OOB into anfds[-1])
            this->_async_event.start(detail::component_of(Derived).transport().native_handle(), this->_async_event.events | EV_WRITE);
        }
    }

    /// A write pass asked for with nothing queued by this call: its eos is owed, whatever writability was watched for.
    /// Output needs no such mark: the write that sends it tells its own.
    void
    write_pass_asked() noexcept {
        if constexpr (detail::steps_handshake<_Derived>)
            _tls_step = false;
    }

    /**
     * @brief Output queued that a TLS write took none of while OpenSSL waits for the PEER (`write_wants_read()`: a
     *        handshake message to read first, Huly QB-1270): readability is watched instead of writability -- the
     *        socket stays writable, and the loop was woken on every pass until the peer answered.
     */
    QB_NOINLINE QB_COLD void
    wait_read_for_write() noexcept {
        this->_async_event.set(EV_READ);
        if constexpr (qb::has_on<_Derived, event::pending_write>) {
            detail::run_session_handler(*this, "on(event::pending_write)", [this] { // a throw ends it (Huly QB-1283)
                auto evt__pending_write = event::pending_write{detail::asked<detail::operation::pending_write>(Derived).pendingWrite()};
                Derived.on(std::move(evt__pending_write));
            });
        }
    }

    /// The readability wait_read_for_write() asked for came -- the peer's message, which the write reads: writability
    /// again, and the write made again when the socket can take it.
    QB_NOINLINE QB_COLD void
    write_after_read() noexcept {
        this->_async_event.set(EV_WRITE);
    }

    /**
     * @brief One step of the transport's handshake while nothing is queued: this object reads nothing, and no write is
     *        there to step it, so its peer waited for the first publication.
     * @details The one direction the next step waits for is watched, none once the handshake is over. A write pass with
     *          nothing queued earns its `eos` here as it does without a handshake, once the socket has room for what
     *          the step sends; a step the peer's message asked for tells nothing, nor when it found no room and is made
     *          again on a writability (`_tls_step`).
     * @return false when the handshake failed: the object ends, with what the transport recorded.
     */
    QB_NOINLINE QB_COLD bool
    step_handshake(bool const write_pass) noexcept
    requires detail::steps_handshake<_Derived>
    {
        auto     &tls   = qb::detail::tls_part(detail::component_of(Derived).transport());
        const int ended = tls.handshake_status();
        if (ended < 0)
            return false;
        const int awaited = ended != 0 ? EV_NONE : tls.handshake_wants_write() ? EV_WRITE : EV_READ;
        this->_async_event.set(awaited);
        const bool asked = write_pass && !_tls_step;
        _tls_step        = !asked && awaited == EV_WRITE;
        if constexpr (qb::has_on<_Derived, event::eos>) {
            if (asked && awaited != EV_WRITE) {
                detail::run_session_handler(*this, "on(event::eos)", [this] { // a throw ends it (Huly QB-1283)
                    auto evt__eos = event::eos{};
                    Derived.on(std::move(evt__eos));
                });
            }
        }
        return true;
    }

protected:
    /**
     * @brief Disposes of resources and finalizes disconnection for the output component.
     * @details This method is called internally when an I/O error occurs or when `disconnect()`
     *          is explicitly initiated. It ensures cleanup happens only once by checking `_is_disposed`.
     *          If `_Derived` implements `on(event::disconnected&&)`, this method is called with the stored `_reason`.
     *          If the component belongs to a server, it stops the watcher and notifies the server. Otherwise it stops the
     *          watcher, ends the transport (`detail::end_transport`, Huly QB-1060, QB-1270: closed after a write error;
     *          given to the thread's loop, which closes it after the peer, when this object ended the connection -- at
     *          once after a size guard) and, if `_Derived` implements `on(event::dispose&&)`, calls that method for
     *          final cleanup. A hook that throws is contained and logged (`detail::run_teardown_hook`): the steps after
     *          it still run (Huly QB-256). The base class (`async::base`) destructor handles unregistering the
     *          `event::io` watcher.
     * @note **Actor Lifecycle Integration:** When used within a `qb::Actor`, this method is called
     *       during the I/O component's cleanup phase. Actors should handle `event::disconnected` to
     *       perform cleanup and potentially call `kill()` if the connection loss requires actor termination.
     */
    void
    dispose() {
        if (_is_disposed)
            return;
        _is_disposed = true;

        if constexpr (detail::answers_what_it_took<_Derived>)
            detail::output_access::seal(Derived); // what was built before the end is never glued to what follows it
        // Who ended the connection (no reason of this object's means a write error did, Huly QB-1060; a kill, its socket
        // refused for good, whoever ended it) and whether all that was queued is written: read before a hook empties it.
        [[maybe_unused]] const bool ended_by_peer = _system_error != 0 || !_reason,
                                    complete      = detail::asked<detail::operation::pending_write>(Derived).pendingWrite() == 0;
        detail::end_cut_stream(detail::component_of(Derived).transport(), complete); // judged before a hook can close the transport itself
        if constexpr (qb::has_on<_Derived, event::disconnected>) {
            detail::run_teardown_hook("on(event::disconnected)", [this] {
                // Its reason and the error of the call that ended the connection: the system's, or over TLS what TLS
                // recorded -- a handshake that failed, a TLS error, a stream cut without the peer's close_notify,
                // where a call's error is told and only there (`detail::disconnected_of`, Huly QB-1284).
                // No reason and no error: the peer's clean end, as before.
                // A plain transport records nothing: the event is built as it was.
                auto evt = detail::disconnected_of(detail::component_of(Derived).transport(), _reason, _system_error);
                Derived.on(std::move(evt));
            });
            // A session whose handler released its server ended with it: the registry told it so as it ended
            // (`detail::server_end_access`) -- its watcher stopped, its transport closed --, and nothing of a server that
            // is gone is read. Its own byte, read as the handler returns: no frame is built in a registry.
            if constexpr (detail::component_t<_Derived>::has_server) {
                if (_is_disposed == detail::ended_with_its_server) [[unlikely]]
                    return;
            }
        }

        if constexpr (detail::asks_write_passes<_Derived>)
            detail::withdraw_write_pass(Derived); // with the watcher, stopped below: nothing of the object stays on its loop

        if constexpr (detail::component_t<_Derived>::has_server) {
            this->_async_event.stop(); // first: a session somebody still holds must not be dispatched again (Huly QB-1270)
            detail::end_cut_stream(detail::component_of(Derived).transport(),
                                   complete && detail::asked<detail::operation::pending_write>(Derived).pendingWrite() == 0);
            // The session has ended, whole: its server is told.
            using keys        = detail::registry_key;
            auto      &server = detail::component_of(Derived).server();
            const auto tell   = [](auto &told, auto &&key) noexcept(noexcept(told.disconnected(std::forward<decltype(key)>(key)))) {
                told.disconnected(std::forward<decltype(key)>(key));
            };
            if constexpr (requires { keys::at_its_end(server, Derived); })
                keys::tell_its_end(server, Derived, keys::at_its_end(server, Derived), tell); // by its key there
            else
                keys::tell_its_end(server, Derived, Derived.id(), tell); // no component of qb's on this base has a server: the class is its own
        } else {
            this->_async_event.stop();
            detail::end_transport(detail::component_of(Derived).transport(), ended_by_peer,
                                  complete && detail::asked<detail::operation::pending_write>(Derived).pendingWrite() == 0,
                                  detail::close_bound(detail::resets_input_per_read<_Derived>, _reason, detail::default_linger),
                                  std::exchange(_nonblocking, false));
            if constexpr (qb::has_on<_Derived, event::dispose>) {
                detail::run_teardown_hook("on(event::dispose)", [this] {
                    auto evt__dispose = event::dispose{};
                    Derived.on(std::move(evt__dispose));
                });
            }
        }
    }
};

/**
 * @class io
 * @ingroup Async
 * @brief CRTP base class for managing bidirectional asynchronous I/O operations with protocol processing.
 *
 * This template class combines input and output capabilities. It uses a single `event::io`
 * watcher to monitor a file descriptor for both read and write readiness. Data is read into
 * an input buffer and processed by a protocol, while outgoing data is buffered and written
 * to the transport when ready.
 *
 * @note **Thread Safety:** This class and all its derived instances are designed for
 *       single-threaded use within a VirtualCore. All event handlers (`on(event::io&)`)
 *       are called sequentially in the same thread. The `_on_message` flag provides
 *       re-entrance protection within the same thread context, not cross-thread protection.
 *       Objects must not be shared between threads.
 *
 * @tparam _Derived The derived class type (CRTP pattern) that provides the transport
 *                  and handles protocol messages and I/O events.
 */
template <typename _Derived>
class io : public base<io<_Derived>, event::io> {
    friend struct detail::server_end_access; // a registry that ends tells the sessions somebody else still owns
    QB_ASKS_THE_CLASS
    /// Whether what the protocol leaves of a read is dropped with its partial state: a datagram transport's flag -- or the
    /// class's own, which 3.3.0 read (Huly QB-1284): a `udp::server` that says `has_reset_on_pending_read = false` puts a
    /// message back together from several datagrams. The object stays a datagram one in everything else.
    template <typename T>
    [[nodiscard]] static constexpr bool
    qb_drops_incomplete_frames() noexcept {
        if constexpr (requires { typename std::bool_constant<static_cast<bool>(T::has_reset_on_pending_read)>; })
            return static_cast<bool>(T::has_reset_on_pending_read);
        else
            return detail::resets_input_per_read<T>;
    }
    /// What a refused `publish()` returns: the class's own `out()`, or the component's with nothing begun in it.
    [[nodiscard]] QB_GNU_ALWAYS_INLINE auto &
    qb_output_as_it_stands() {
        if constexpr (detail::class_operations::declared<detail::operation::out, _Derived>())
            return Derived.out();
        else
            return detail::output_access::as_it_stands(Derived);
    }
    /// `publish()`, on the queue whose type it found: the class's `Own` or its component's.
    template <typename Queue, bool Own, typename... _Args>
    QB_GNU_ALWAYS_INLINE Queue &
    qb_publish(_Args &&...args) {
        constexpr bool out_had_its_type = Own == detail::class_operations::declared<detail::operation::out, _Derived>();
        static_assert(out_had_its_type, "qb::io: publish() is called above this class's out(), which has no type there: write out() "
                                        "above that call, or with its return type");
        if (unlikely(_is_disposed || _reason))
            return qb_output_as_it_stands(); // refused: nothing is begun for it
        // The class's own cap where it names one, as in 3.3.0; the transport's, where a `tcp::client`'s has one.
        const auto max_write = qb_write_cap(Derived);
        if (unlikely(max_write != static_cast<std::size_t>(-1)
                     && detail::asked<detail::operation::pending_write>(Derived).pendingWrite() >= max_write)) {
            _system_error = 0;
            disconnect(event::disconnect_reason::buffer_overflow);
            return qb_output_as_it_stands(); // refused too
        }

        watch_writability();
        // The one `out()` of this publish, as `output<>::publish()` names it: the operands are appended to what
        // it returns, and that is what is returned.
        auto &queue = detail::asked<detail::operation::out>(Derived).out();
        if constexpr (sizeof...(_Args)) {
            const auto before = detail::asked<detail::operation::pending_write>(Derived).pendingWrite();
            (queue << ... << std::forward<_Args>(args));
            const auto after = detail::asked<detail::operation::pending_write>(Derived).pendingWrite();
            if (unlikely(max_write != static_cast<std::size_t>(-1) && after > max_write)) {
                const auto added    = after - before;
                const auto overflow = after - max_write;
                if constexpr (requires { queue.free_back(std::size_t{}); }) {
                    if (overflow <= added)
                        queue.free_back(overflow);
                }
                _system_error = 0;
                disconnect(event::disconnect_reason::buffer_overflow);
            }
        }
        return queue;
    }
    /// What a class may not name alone (Huly QB-1284): 3.3.0 withheld output, or left input unread, on its word.
    template <typename T>
    QB_GNU_ALWAYS_INLINE static constexpr void
    qb_writes_what_it_counts() noexcept {
        constexpr bool own_pending_write_has_its_write =
            detail::class_operations::supplied<detail::operation::pending_write, detail::operation::write, T>();
        static_assert(own_pending_write_has_its_write, "qb::io: this class's pendingWrite() hides the count of the output that write() "
                                                       "sends: rename it, or provide write() with it");
        constexpr bool own_out_has_its_write = detail::class_operations::supplied<detail::operation::out, detail::operation::write, T>();
        static_assert(own_out_has_its_write, "qb::io: this class's out() takes what publish() appends, and qb's write() does not send it: "
                                             "rename it, or provide write() with it");
    }
    /// `class_operations::shows_its_out()`, asked with this base's access.
    template <typename T>
    [[nodiscard]] static constexpr bool
    qb_shows_its_out() noexcept {
        if constexpr (
            requires { typename std::type_identity_t<decltype(&T::out)>; } || requires(T &object, char const octet) { object.out() << octet; })
            return detail::class_operations::declared<detail::operation::out, T>();
        else
            return false;
    }
    /// Whether nothing is left to send, in the class's queue nor in its component's: only then does a stream end whole.
    [[nodiscard]] QB_GNU_ALWAYS_INLINE bool
    qb_all_is_written() noexcept {
        if constexpr (detail::class_operations::declared<detail::operation::pending_write, _Derived>()) {
            if (static_cast<std::size_t>(Derived.pendingWrite()) != 0)
                return false;
        }
        return detail::component_of(Derived).pendingWrite() == 0;
    }
    /// `has_server` is read of qb's own base: whether a server registered this object, and is told of its end. 3.3.0 read
    /// the class's: one that says otherwise -- a session that keeps its end from its server, a standalone client that tells
    /// a server of its own -- is told so here; one that says the same again is what it was (Huly QB-1284).
    template <typename T>
    QB_GNU_ALWAYS_INLINE static constexpr void
    qb_has_the_server_of_its_base() noexcept {
        if constexpr (requires { typename std::bool_constant<static_cast<bool>(T::has_server)>; }) {
            constexpr bool has_server_is_its_bases = static_cast<bool>(T::has_server) == static_cast<bool>(detail::component_t<T>::has_server);
            static_assert(has_server_is_its_bases,
                          "qb::io: has_server says whether a server registered this object, and this class gives it another "
                          "value than qb's base does: rename it, and tell a server of its own in "
                          "on(qb::io::async::event::disconnected &&)");
        }
    }

    /// The write cap `publish()` holds: the class's own where it names one, as in 3.3.0; its transport's otherwise.
    template <typename T>
    [[nodiscard]] QB_GNU_ALWAYS_INLINE static std::size_t
    qb_write_cap(T &object) {
        return static_cast<std::size_t>(detail::asked<detail::operation::max_write_buffer_size>(object).max_write_buffer_size());
    }
    /// Whether a datagram object names that cap itself.
    template <typename T>
    [[nodiscard]] static constexpr bool
    qb_names_its_write_cap() noexcept {
        using transport = std::remove_reference_t<decltype(detail::datagram_transport(detail::component_of(std::declval<T &>())))>;
        if constexpr (requires { typename std::type_identity_t<decltype(&T::max_write_buffer_size)>; })
            return detail::class_operations::answered<detail::operation::max_write_buffer_size, T>()
                   && !detail::given_by<decltype(&T::max_write_buffer_size), transport>;
        else // a template, an overload set
            return detail::class_operations::answered<detail::operation::max_write_buffer_size, T>();
    }
    /// One `write()`, the class's or its component's, with this base's access: its answer as a number.
    template <typename T>
    QB_GNU_ALWAYS_INLINE static auto
    qb_write(T &object) noexcept(noexcept(detail::octets_written(detail::component_for_write(object).write()))) {
        return detail::octets_written(detail::component_for_write(object).write());
    }
    friend struct detail::write_pass_access;
    [[nodiscard]] static std::size_t
    qb_queued(_Derived &object) noexcept {
        return static_cast<std::size_t>(detail::asked<detail::operation::pending_write>(object).pendingWrite());
    }
    friend std::type_identity<io>
    qb_part_found(qb::detail::part_tag<io>, const volatile void *) {
        return {};
    }
    using base_t                    = base<io<_Derived>, event::io>;
    IProtocol            *_protocol = no_protocol(); /**< Active protocol; the NoProtocol sentinel (never null) until switch_protocol(). */
    detail::protocol_list _protocol_list;            /**< Owned protocols; one a dispatch cleared ends once it has returned (QB-1278). */
    bool                  _on_message   = false;     /**< Internal flag for re-entrance protection in `on(event::io&)`. */
    unsigned char         _is_disposed  = 0;         /**< `dispose()` ran: once. `detail::ended_with_its_server`: a session's server ended. */
    bool                  _lingering    = false;     /**< A delivered close_after_deliver() waits for its peer. */
    bool                  _linger_spent = false;     /**< The linger bound elapsed: the next dispatch ends it. */
    int                   _reason       = 0;         /**< Disconnection reason code. */
    int                   _system_error = 0;         /**< Stores the system error code (errno) if an I/O error occurred. */
    bool                  _tls_arm      = false;     /**< TLS: an empty arm made while a read waits to write -- its eos (Huly QB-1270). */
    bool                  _tls_held     = false;     /**< TLS: OpenSSL holds a record the socket did not take (Huly QB-1270). */
    std::uint8_t          _read_paused  = 0;         /**< Where reading stands, a `detail::read_state` (`pause_reading()`). */
    bool                  _nonblocking  = false;     /**< start() made the descriptor non-blocking: its end sets no mode (Huly QB-1284). */
    bool                  _read_waits   = false;     /**< TLS: writability was watched for a read; the transport says if one waits still. */
    bool                  _tls_read_due = false;     /**< TLS: a record OpenSSL held left under a suspension: a read is due at the resume. */
    bool                  _closes_clean = false;     /**< `close_after_deliver()` ended the protocol: no error of it (Huly QB-1424). */
    std::uint8_t          _starts       = 0;         /**< start() counted: whether a handler started the object on another connection. */
    std::size_t _max_message_size       = QB_MAX_MESSAGE_SIZE; /**< Maximum allowed message size for DoS protection. Configurable at runtime. */
    std::size_t _bytes_read             = 0;                   /**< Total number of bytes read from the transport. */
    std::size_t _bytes_written          = 0;                   /**< Total number of bytes written to the transport. */
    std::size_t _messages_processed     = 0;                   /**< Total number of messages successfully processed. */

    /// A datagram's admission and its end (Huly QB-1284).
    friend detail::datagram_builder<io, _Derived>;
    friend detail::datagram_builder<io, _Derived, true>;

    /**
     * @brief The bound of a lingering close (Huly QB-1089): armed when a server session's close_after_deliver()
     *        has delivered its output, it ends the linger of a peer that neither closes nor stops sending.
     *        Its callback only flags the expiry and feeds the io watcher: the session is disposed from the
     *        io dispatch, never from under this timer, which the session owns.
     */
    class linger_timer : public with_timeout<linger_timer> {
        io &_owner;

    public:
        linger_timer(io &owner, qb::duration bound)
            : with_timeout<linger_timer>(bound)
            , _owner(owner) {}

        void
        on(event::timer const &) noexcept {
            _owner.linger_expired();
        }
    };

    qb::duration                  _linger = std::chrono::seconds(2); /**< set_linger(): the bound of a lingering close. */
    std::unique_ptr<linger_timer> _linger_timer;                     /**< Alive while lingering() is true. */

    /**
     * @brief Begins a lingering close once a server session's close_after_deliver() has delivered everything
     *        (Huly QB-1089): the sending side is shut down -- the peer reads the delivered bytes, a TLS session's close_notify, EOF --
     *        and what the peer still sends is read and dropped until it closes, the socket fails, or
     *        linger() elapses; then the session is disposed. Closing at once would close a socket whose input
     *        is unread, which TCP turns into a reset, and a reset can destroy the delivered bytes before the
     *        peer reads them (Windows drops data received and not yet read).
     * @return False when there is nothing to linger for -- a disconnect() since (the `eos` hook may have called
     *         it), a linger() of zero, a standalone object (its dispose() gives the descriptor to the loop, which
     *         closes it after the peer: `detail::end_transport`), a datagram transport, a socket already gone or
     *         reset -- and the caller disposes at once, as before.
     */
    QB_NOINLINE QB_COLD bool
    begin_linger() noexcept {
        if (_reason)
            return false;
        if (_lingering)
            return true;
        if constexpr (detail::component_t<_Derived>::has_server && !detail::resets_input_per_read<_Derived>
                      && !qb_drops_incomplete_frames<_Derived>() && detail::has_socket_transport<_Derived>) {
            if (_linger <= qb::duration::zero())
                return false;
            const auto handle = detail::component_of(Derived).transport().native_handle();
            if (handle == qb::io::invalid_socket || !detail::shutdown_send(detail::component_of(Derived).transport(), handle))
                return false;
            try {
                _linger_timer = std::make_unique<linger_timer>(*this, _linger);
            } catch (...) {
                return false; // no bound, no linger: closing at once is what it did before
            }
            _lingering    = true;
            _linger_spent = false;
            detail::asked<detail::operation::reset_input>(Derived).in().reset();
            this->_async_event.set(EV_READ);
            return true;
        } else {
            return false;
        }
    }

    /**
     * @brief The drain of a connection that ends: all output flushed and a reason pending, or the protocol marked not-ok by
     *        close_after_deliver(). Out of line, the whole of it: on x86-64 its blocks were laid inside the drain's success
     *        path of `handle_write()`.
     * @return False to dispose now -- its `_system_error` finalized at `error:` (a graceful close reports
     *         none) --; true when the dispatch goes on: a linger begun, or one asked for a write pass.
     * @details The invariant of a lingering close: every dispatch of a lingering session that
     *          returns without ending it has consulted the bound. Its dispatches reach the bound here or in
     *          `linger_read()`, the one dispatch that neither read nor wrote; its protocol not ok, no other path of
     *          `on(event::io)` serves it.
     */
    QB_NOINLINE QB_COLD bool
    drained_to_an_end() noexcept {
        // A lingering session asked for a write pass with nothing queued -- ready_to_write(), an empty publish() -- wrote
        // nothing, its eos told when it delivered: readability alone again, and no eos -- told at every pass, its loop woken
        // at each, and the session never ended (3.3.0's). Its bound is consulted first: the bound's
        // one event, merged into this write pass, would be lost with it, and the session never end.
        // It ends as at its bound: the same end, from `error:`.
        if (_lingering && !_reason) [[unlikely]] {
            if (_linger_spent)
                return false;
            this->_async_event.set(EV_READ);
            return linger_drain(); // its peer read here too: asked at every pass, no dispatch reaches linger_read() (QB-1284)
        }
        // A graceful close-after-deliver earns its `eos` (all buffered data written and sent), as the write-only
        // sibling's every drain does: close_after_deliver() is the one case the user asked to be told of final
        // delivery. Scoped to `!_reason`: an aborting disconnect() delivered nothing and stays silent.
        if (!_reason) {
            if constexpr (qb::has_on<_Derived, event::eos>) {
                const auto connection = _starts;
                // A throw ends a connection (`handler_error`, Huly QB-1283): begin_linger() below answers false to the
                // reason, as to a disconnect() the hook made.
                if constexpr (detail::destructible_object<_Derived>) {
                    // An object its handlers may destroy (`destructible_in_handlers`): its frame's mark, read before the
                    // hook; set, this returns at once and its caller tests the mark too.
                    const detail::frame_mark mark{Derived};
                    detail::run_session_handler<detail::after_throw_of<_Derived>>(*this, "on(event::eos)", [this] {
                        auto evt__eos = event::eos{};
                        Derived.on(std::move(evt__eos));
                    });
                    if (mark.destroyed()) [[unlikely]]
                        return true;
                } else
                    detail::run_session_handler<detail::after_throw_of<_Derived>>(*this, "on(event::eos)", [this] {
                        auto evt__eos = event::eos{};
                        Derived.on(std::move(evt__eos));
                    });
                // Closed by that hook, it ends as its caller finds it; started on another connection, that one goes on:
                // neither is the delivered one, whose peer is waited for below (Huly QB-1424).
                if (lost_its_transport() || connection != _starts)
                    return true;
            }
        }
        // Delivered -- and, for a server session, not closed yet: a peer still sending would turn the close into a
        // reset that can destroy what was just delivered (Huly QB-1089). begin_linger() answers false to a
        // disconnect() -- an abort, or one the eos hook made -- itself.
        return begin_linger();
    }

    /**
     * @brief Serves one dispatch of a lingering close: drops what the peer sent; a read cap of 0, which drains nothing, ends it.
     * @details Bounded in time alone, on purpose: this linger exists so that a peer that is STILL SENDING -- an upload
     *          answered early, a request refused -- reads the reply, and a bound in octets would reset exactly that
     *          peer on a fast link (on Windows a reset drops the reply it has not read yet). The loop's own close
     *          after the peer -- a session's `disconnect()` or framing error, and every close of a standalone
     *          object, its `close_after_deliver()` included -- stops at a count of octets as well
     *          (`detail::close_after_peer`, Huly QB-1270).
     * @return False once the linger ends -- the peer closed (EOF), the socket failed, the bound elapsed, or the read is refused.
     */
    QB_NOINLINE QB_COLD bool
    linger_read(event::io const &event) noexcept {
        if (_linger_spent || (event._revents & EV_ERROR))
            return false;
        return !(event._revents & EV_READ) || linger_drain();
    }

    /// What a lingering session's peer sent, read and dropped -- a read that would block reads nothing (Huly QB-1284: a
    /// session asked for a write pass at every pass of its loop reads its peer from its write pass). False at its end.
    QB_NOINLINE QB_COLD bool
    linger_drain() noexcept {
        const auto ret = static_cast<std::size_t>(detail::asked<detail::operation::read>(Derived).read());
        if (ret == static_cast<std::size_t>(-1))
            return qb::io::socket::not_recv_error(qb::io::socket::get_last_errno()); // EOF reads -1 with no error
        detail::asked<detail::operation::reset_input>(Derived).in().reset();
        return ret != static_cast<std::size_t>(-2); // refused with the buffer empty: a cap of 0 -- nothing can be drained
    }

    /// The linger bound elapsed: flagged here, ended by the dispatch this feeds (linger_timer).
    void
    linger_expired() noexcept {
        if (lost_its_transport() && !this->_async_event.is_active()) [[unlikely]] {
            end_linger(); // stopped, then closed, from no handler of its own: let go, there is nobody to tell (Huly QB-1424)
            return;
        }
        _linger_spent = true;
        this->_async_event.feed_event(EV_READ);
    }

    /// Ends a lingering close's bookkeeping: its timer is stopped and released.
    void
    end_linger() noexcept {
        _lingering    = false;
        _linger_spent = false;
        _linger_timer.reset();
    }

    /**
     * @brief Whether this object has no transport any more: a handler that has just returned closed it -- `close()`,
     *        `transport().close()` --, or handed it over (Huly QB-1424).
     * @details The one question of a dispatch, asked where a handler returned to it, before anything else of the pass: the
     *          number the descriptor had is the system's, which may have given it to another object already. Nothing more is
     *          read, written, dispatched or asked of the loop then: the pass goes to `closed:`.
     */
    [[nodiscard]] QB_GNU_ALWAYS_INLINE bool
    lost_its_transport() noexcept {
        if constexpr (requires { detail::component_of(Derived).transport().native_handle() == qb::io::invalid_socket; })
            return detail::component_of(Derived).transport().native_handle() == qb::io::invalid_socket;
        else
            return false;
    }

    /// Whether an object that lost its transport ends there, as `disconnect()` ends it: with the reason it was given,
    /// `user_initiated` otherwise, and no error. Not one that was stopped, or whose transport was handed over -- a session
    /// taken out of its server --: it is told nothing, as by `stop()`, and the bound of a wait for its peer ends with it.
    [[nodiscard]] QB_NOINLINE QB_COLD bool
    ends_by_its_own_close() noexcept {
        if (detail::ends_by_its_own_close(this->_async_event, _is_disposed, _reason, _system_error))
            return true;
        if (_lingering)
            end_linger();
        return false;
    }
    friend struct detail::closed_by_a_handler; // the same question, asked from outside a dispatch of this base

    /**
     * @brief A TLS read that must write before it reads -- a handshake message answering what it took -- could not,
     *        the socket refusing that write (`read_wants_write()`, Huly QB-1270): writability alone is watched, and the
     *        read made again when it comes (`tls_took_nothing()`, `tls_read_drives()`). The peer usually waits for that
     *        message: on readability alone the connection stalled. And OpenSSL reads nothing before that write leaves:
     *        readability watched too -- input queued behind the peer's handshake message -- would dispatch the read
     *        again on every pass, whatever else asked for writability. Output queued waits for the handshake, which
     *        the read drives (`tls_read_drives()`); an empty arm, made before the wait (writability watched with
     *        nothing queued) or during it, is kept aside (`_tls_arm`) and earns its eos when writability comes.
     */
    QB_NOINLINE QB_COLD void
    watch_write_for_read() noexcept {
        _read_waits       = true;
        const int watched = this->_async_event.events & (EV_READ | EV_WRITE);
        if (watched != EV_WRITE) {
            if ((watched & EV_WRITE) && !detail::asked<detail::operation::pending_write>(Derived).pendingWrite())
                _tls_arm = true;
            this->_async_event.set(EV_WRITE);
        }
    }

    /// Output left queued after a TLS write pass that did not watch both directions: both again -- writability alone
    /// while close_after_deliver() drains, its read pass off (Huly QB-294).
    QB_NOINLINE QB_COLD void
    rearm_queued_output() noexcept {
        const int want = _protocol->ok() ? read_interest() | EV_WRITE : EV_WRITE; // no readability under a suspension
        if ((this->_async_event.events & (EV_READ | EV_WRITE)) != want)
            this->_async_event.set(want);
    }

    /// The events a start() arms: a TLS read that waited to write, or that begins the handshake, waits for writability
    /// alone (output queued waits with it: watch_write_for_read()).
    [[nodiscard]] int
    start_events() noexcept {
        if constexpr (detail::tls_io<_Derived>) {
            if (qb::detail::tls_part(detail::component_of(Derived).transport()).read_wants_write()) {
                _read_waits = true;
                return EV_WRITE;
            }
        }
        return detail::asked<detail::operation::pending_write>(Derived).pendingWrite() ? read_interest() | EV_WRITE
                                                                                       : read_interest(); // none under a suspension
    }

    /**
     * @brief Output queued while a handshake is under way after the first -- a TLS 1.2 renegotiation, a TLS 1.3
     *        post-handshake message (`rehandshaking()`, Huly QB-1270): the read drives it, and what is queued is
     *        written once it completes. OpenSSL takes the peer's application data during such a handshake from
     *        `SSL_read()` alone; an `SSL_write()` made then drives the handshake too, and ended the connection when the
     *        peer's next record was application data (a TLS 1.2 server may send it behind its HelloRequest).
     * @details The read just made (`read_made`): the handshake waits for the peer -- readability alone; writability,
     *          which the socket keeps, would wake the loop on every pass. Otherwise -- writability, the read's or the
     *          output's -- the read is made now: it writes what the handshake has to, the message a read that waited
     *          to write could not send included. The read pass that completes the handshake writes what is queued. Not
     *          while close_after_deliver() drains: its read pass is off, and the write drives the handshake, as before
     *          -- application data the peer sends then still ends the connection (measured with OpenSSL 3.5.7, as before).
     */
    QB_NOINLINE QB_COLD void
    tls_read_drives(bool read_made) noexcept {
        if ((this->_async_event.events & (EV_READ | EV_WRITE)) != EV_READ)
            this->_async_event.set(EV_READ);
        if (!read_made)
            this->_async_event.feed_event(EV_READ);
        if constexpr (qb::has_on<_Derived, event::pending_write>) {
            detail::run_session_handler(*this, "on(event::pending_write)", [this] { // a throw ends it (Huly QB-1283)
                auto evt__pending_write = event::pending_write{detail::asked<detail::operation::pending_write>(Derived).pendingWrite()};
                Derived.on(std::move(evt__pending_write));
            });
        }
    }

    /**
     * @brief The record OpenSSL held -- for a full socket, or after a socket error a write is made again after -- has
     *        left (Huly QB-1270): a read is made now. A renegotiation the peer asked for meanwhile -- a HelloRequest read
     *        while that record was held -- waits in OpenSSL for its next read or write with nothing left to write
     *        (`ssl3_renegotiate_check()`), and the peer waits for the ClientHello: on readability alone the connection
     *        stalled. A read starts it, and takes the peer's interleaved application data as only a read can
     *        (`tls_read_drives()`); one that finds nothing costs an `SSL_read()` whose `recv()` would block, and a
     *        dispatch. Not while close_after_deliver() drains: its read pass is off. The mark outlives a start(): a
     *        stop and a start on the same connection keep the record OpenSSL holds. Under a suspension of the reading
     *        that read would be the application's: it waits for the resume, which makes it (`feed_held_input()`); a
     *        renegotiation the peer asked for waits with it.
     */
    QB_NOINLINE QB_COLD void
    tls_held_flushed() noexcept {
        _tls_held = false;
        if (reading_paused())
            _tls_read_due = true; // no handshake is under way: OpenSSL has just taken the application's octets
        else if (_protocol->ok())
            this->_async_event.feed_event(EV_READ);
    }

    /// A connection's reading leaves nothing to the next one's: no suspension, no input retained, no record OpenSSL held,
    /// no read due for it.
    void
    reading_starts_over() noexcept {
        _read_paused = detail::read_flowing;
        _tls_held = _tls_read_due = false;
    }

    // ---- Reading suspended (`pause_reading()`, Huly QB-1270): everything but two tests is here, out of line -------

    /// The readability a component watches for the application: none while its reading is suspended, unless the
    /// transport needs the reads itself. What a drain and a re-arm of queued output set, where they set `EV_READ`.
    [[nodiscard]] int
    read_interest() noexcept {
        if (reading_paused()) [[unlikely]]
            return suspended_read_interest();
        return EV_READ;
    }

    QB_NOINLINE QB_COLD int
    suspended_read_interest() noexcept {
        return reads_watched_under_a_suspension() ? EV_READ : EV_NONE;
    }

    /// Whether readability is watched although the reading is suspended: by the transport (a handshake under way), by
    /// a lingering close reading its peer out, or by a close under way -- `close_after_deliver()`, a protocol that is
    /// not ok: the read pass is off, and with nothing queued the peer's end is all that close waits for. Asked
    /// wherever a suspended component's watch is computed -- at the suspension, at a drain, at a `start()` --, so that
    /// a `stop()` and a `start()` leave a close what it watched.
    [[nodiscard]] bool
    reads_watched_under_a_suspension() noexcept {
        return _lingering || (!_protocol->ok() && _protocol != no_protocol()) || transport_needs_read();
    }

    /// Whether the transport itself needs reads while the application's are suspended: a TLS handshake under way, the
    /// first or a later one (`handshaking()`).
    [[nodiscard]] bool
    transport_needs_read() noexcept {
        if constexpr (detail::tls_io<_Derived>)
            return qb::detail::tls_part(detail::component_of(Derived).transport()).handshaking();
        else
            return false;
    }

    /// Whether the input buffer holds octets.
    [[nodiscard]] bool
    buffers_input() noexcept {
        if constexpr (requires { detail::asked<detail::operation::pending_read>(Derived).pendingRead(); })
            return detail::asked<detail::operation::pending_read>(Derived).pendingRead() != 0;
        else
            return false;
    }

    /// Readability is no longer watched for the application -- unless something else still reads
    /// (`reads_watched_under_a_suspension()`: the transport, a lingering close, a close under way).
    QB_NOINLINE QB_COLD void
    suspend_read_interest() noexcept {
        if ((this->_async_event.events & EV_READ) && !reads_watched_under_a_suspension())
            this->_async_event.set(this->_async_event.events & ~EV_READ);
    }

    /// The resume: readability watched again -- the mask alone, a stopped watcher stays stopped --, and, outside a read
    /// pass, when the suspension retained input, the dispatch that slices it asked of the loop
    /// (`slice_retained_from_loop()`).
    QB_NOINLINE QB_COLD void
    resume_read_interest() noexcept {
        if (!(this->_async_event.events & EV_READ)) {
            int awaited = EV_READ; // a TLS read that waits to write reads again once that write leaves
            if constexpr (detail::tls_io<_Derived>) {
                if (_protocol->ok() && qb::detail::tls_part(detail::component_of(Derived).transport()).read_wants_write()) {
                    _read_waits = true;
                    awaited     = EV_WRITE;
                }
            }
            this->_async_event.set(this->_async_event.events | awaited);
        }
        // The handler that suspended resumed before it returned: its read pass goes on by itself. Not a protocol's
        // destructor that resumes while the retired protocols end: no read pass follows it (Huly QB-1278).
        if (in_message_dispatch())
            _read_paused = detail::read_flowing;
        else
            slice_retained_from_loop();
    }

    /// What a suspension retained is sliced by a dispatch asked of the loop, never by the call that ends the
    /// suspension. Owed (`read_retained`) until that dispatch: a watcher that is stopped is asked nothing now,
    /// and a `stop()` drops what was asked -- `start()` asks again. With nothing retained the reading goes on, and what
    /// the transport holds is asked for as after a read.
    QB_NOINLINE QB_COLD void
    slice_retained_from_loop() noexcept {
        if (_read_paused == detail::read_retained && _protocol->ok() && buffers_input()) {
            if (this->_async_event.is_active())
                this->_async_event.feed_event(EV_READ);
        } else {
            _read_paused = detail::read_flowing;
            feed_held_input();
        }
    }

    /// A dispatch of this component was REFUSED while retired protocols ended -- one of their destructors ran the loop
    /// under the raised flag, and no slicing loop follows to make good the slice a `resume_reading()` owes, the
    /// teardown a `disconnect()` fed, input the transport holds below its descriptor, the loop's error
    /// (`detail::protocol_list::dispatch_refused()`). Asked of the loop again, as it was asked: the loop's
    /// error as itself, the event a `disconnect()` feeds, whatever the watcher's state; a
    /// readiness only of a watcher still started -- `start()` asks again (Huly QB-1278).
    QB_NOINLINE QB_COLD void
    protocols_ended(std::uint32_t const refused) noexcept {
        if ((refused & detail::refused_error) != 0u)
            detail::feed_own_watcher(this->_async_event, EV_ERROR | EV_READ | EV_WRITE); // never EV_UNDEF: no kill
        else if ((refused & detail::refused_more) != 0u)
            detail::feed_own_watcher(this->_async_event, EV_UNDEF);
        else if (this->_async_event.is_active())
            this->_async_event.feed_event(static_cast<int>(refused));
    }

    /**
     * @brief The read branch of a dispatch for a component whose reading is not flowing.
     * @details Resumed with input retained: that input is sliced, then nothing more is read in this dispatch --
     *          readability is watched again, so what the socket holds, an end included, comes at the next pass, after
     *          what was retained and once; what a TLS session holds is asked for (`feed_held_input()`). Suspended:
     *          nothing is read for the application, and the dispatch -- a readiness queued before the suspension -- is
     *          served. Over TLS a handshake under way needs its reads: they are made, what they bring of the
     *          application's is retained, and readability is watched for as long as that handshake lasts. A renegotiation
     *          the peer asks for waits for the resume, in the socket or in OpenSSL.
     */
    QB_NOINLINE QB_COLD auto
    suspended_read() noexcept -> detail::suspended_dispatch {
        if (!reading_paused()) {
            _read_paused = detail::read_flowing;
            // The dispatch owns the lifetime mark and the only framing loop. Retained bytes precede any new read.
            return detail::suspended_dispatch::resumed;
        }
        if constexpr (detail::tls_io<_Derived>) {
            if (!transport_needs_read()) {
                suspend_read_interest();
                return detail::suspended_dispatch::served;
            }
            const auto ret = static_cast<std::size_t>(detail::asked<detail::operation::read>(Derived).read());
            if (ret == static_cast<std::size_t>(-1)) {
                if (qb::io::socket::not_recv_error(qb::io::socket::get_last_errno())) {
                    if (qb::detail::tls_part(detail::component_of(Derived).transport()).read_wants_write())
                        watch_write_for_read();
                    return detail::suspended_dispatch::returned;
                }
                return detail::suspended_dispatch::failed;
            }
            if (ret == static_cast<std::size_t>(-2)) {
                _system_error = 0;
                _reason       = -3; // Buffer size limit exceeded (DoS protection)
                return detail::suspended_dispatch::failed;
            }
            _bytes_read += ret;
            if (ret != 0)
                _read_paused = static_cast<std::uint8_t>(_read_paused | detail::read_retained);
            // A handshake nothing had watched for -- one the program began on the session itself -- needs the peer's
            // answer: readability, until the read that completes it drops it (below).
            if (!(this->_async_event.events & EV_READ) && transport_needs_read())
                this->_async_event.set(this->_async_event.events | EV_READ);
        }
        suspend_read_interest();
        return detail::suspended_dispatch::served;
    }

    /**
     * @brief The writability a suspended TLS component watches, nothing queued: whether an empty arm asked for it, which is
     *        answered here as any write pass answers it, with its `eos`.
     * @details It may be a read's instead: when a handshake is under way, or when this object watched it for one
     *          (`_read_waits`), and the transport says that a read waits to write. The drain's own question -- a
     *          handshake under way? -- is asked once for both (Huly QB-1284).
     */
    QB_NOINLINE QB_COLD bool
    suspended_arm() noexcept {
        const bool handshaking = transport_needs_read();
        if ((handshaking || _read_waits) && qb::detail::tls_part(detail::component_of(Derived).transport()).read_wants_write())
            return false;
        _tls_arm = _read_waits = false;
        return drained(handshaking ? EV_READ : EV_NONE);
    }

    /**
     * @brief A TLS write pass that took nothing (Huly QB-1270): whether this answered the dispatch.
     * @details Nothing queued, readability watched: an empty arm (`ready_to_write()`, `publish()` with no operand),
     *          answered as any write pass answers it, with its `eos`. Nothing queued, writability alone: the
     *          writability watch_write_for_read() asked for -- only it, and a close_after_deliver() drain (its read
     *          pass off: left to the write pass), watch writability alone. Readability alone again, and the read made
     *          again now; an `eos` only when an empty arm was made before or during the wait (`_tls_arm`), none for the read's
     *          writability. Output queued that OpenSSL took none of while it waits for the PEER (`write_wants_read()`:
     *          a handshake message to read first -- the first handshake, still in progress): writability is no longer
     *          watched -- the socket stays writable, and the loop was woken on every pass until the peer answered --;
     *          the read pass, which reads that message, makes the write again (during a drain, the read readiness
     *          path arms writability again: `on(event::io)`). Otherwise -- a full socket -- what any write pass does,
     *          the record OpenSSL then holds marked: the write that sends it makes a read follow (`tls_held_flushed()`).
     */
    QB_NOINLINE QB_COLD bool
    tls_took_nothing() noexcept {
        if (!detail::asked<detail::operation::pending_write>(Derived).pendingWrite()) {
            if ((this->_async_event.events & EV_READ) || _reason || !_protocol->ok())
                return false;
            // Writability alone is also what a SUSPENDED component watches when it is asked for an empty arm
            // (`pause_reading()`).
            if (reading_paused() && suspended_arm())
                return true;
            _read_waits = false;
            this->_async_event.set(EV_READ);
            this->_async_event.feed_event(EV_READ);
            return !_tls_arm; // an empty arm earns its eos (cleared with it), the read's writability none
        }
        if (!qb::detail::tls_part(detail::component_of(Derived).transport()).write_wants_read()) {
            _tls_held = true; // the write that sends it makes a read follow: tls_held_flushed()
            return false;
        }
        this->_async_event.set(EV_READ);
        if constexpr (qb::has_on<_Derived, event::pending_write>) {
            detail::run_session_handler(*this, "on(event::pending_write)", [this] { // a throw ends it (Huly QB-1283)
                auto evt__pending_write = event::pending_write{detail::asked<detail::operation::pending_write>(Derived).pendingWrite()};
                Derived.on(std::move(evt__pending_write));
            });
        }
        return true;
    }

public:
    typedef io<_Derived>        base_io_t;          /**< Base I/O type alias for CRTP. */
    constexpr static const bool has_server = false; /**< Indicates this component is not inherently a server. */

    /**
     * @brief Default constructor.
     * Initializes the I/O component without a specific protocol.
     */
    io() = default;

    /**
     * @brief Constructor with an initial protocol instance.
     * @param protocol Pointer to an existing protocol instance. This `io` component will use it and
     *                 take ownership by adding it to its internal list of protocols.
     */
    io(IProtocol *protocol)
        : _protocol(protocol ? protocol : no_protocol()) { // keep the never-null invariant
        if (protocol)
            _protocol_list.push_back(std::unique_ptr<IProtocol>(protocol));
    }

    /**
     * @brief Deleted copy constructor.
     */
    io(io const &) = delete;

    /**
     * @brief Destructor.
     * @details RAII: `_protocol_list` destroys every protocol it owns, those a dispatch retired included.
     */
    ~io() noexcept = default;

    /**
     * @brief Switches to a new protocol for I/O processing, taking ownership.
     * @tparam _Protocol The concrete `AProtocol` type to instantiate.
     * @tparam _Args Argument types for the `_Protocol` constructor.
     * @param args Arguments to forward to the `_Protocol` constructor.
     * @return Pointer to the newly created and activated protocol instance if successful (protocol's `ok()` returns true),
     *         otherwise `nullptr` (and the created protocol instance is deleted).
     * @details The new protocol instance is added to an internal list and will be cleaned up by this `io` component's destructor.
     *          The current active protocol is set to this new instance. Previous protocols in the list are not deleted by this call.
     *
     * @note **Usage:** This method is typically called during initialization or when switching between different message formats.
     *       For example, you might switch from a handshake protocol to a main protocol after authentication.
     *
     * @note **Error Handling:** If the protocol constructor throws an exception, it will propagate to the caller.
     *       If `ok()` returns false, the protocol is immediately deleted and `nullptr` is returned.
     *
     * @note **Memory Management:** The protocol instance is owned by this component and is deleted by
     *       `clear_protocols()` -- once the dispatch has returned when called from one (QB-1278) -- or with the component.
     */
    template <typename _Protocol, typename... _Args>
    _Protocol *
    switch_protocol(_Args &&...args) {
        auto up = std::make_unique<_Protocol>(std::forward<_Args>(args)...);
        if (up->ok()) {
            auto *raw = up.get();
            _protocol_list.push_back(std::move(up));
            _protocol     = raw;
            _closes_clean = false;
            return raw;
        }
        return nullptr;
    }

    /**
     * @brief Ends every owned protocol; the NoProtocol sentinel is active once it returns, or what a destructor switched in.
     * @details One rule: a protocol is not destroyed under a pass. From the read loop's dispatch -- a protocol's
     *          `onMessage()`, the handler it calls, anything they call, a handler that has re-armed its component
     *          (`start()`, `reset_io_state()`) included -- and from under a `protocol_pass()` they end once the
     *          outermost of those has returned (Huly QB-1278). Outside any pass they are destroyed before it
     *          returns.
     */
    void
    clear_protocols() {
        _protocol = no_protocol(); // first: a destructor's switch_protocol() stays the active one; never null
        if constexpr (detail::destructible_object<_Derived>) {
            // An object a protocol's destructor may destroy (`destructible_in_handlers`): what ends here ends under a
            // frame of it, whose mark is read after each destructor. Nothing for any other object.
            const detail::handler_destructible::frame scope{Derived};
            _protocol_list.clear(_on_message, scope);
        } else
            _protocol_list.clear(_on_message);
    }

    /**
     * @brief Opens a pass: until the object it returns is destroyed, `clear_protocols()` retires the protocols
     *        instead of destroying them, as it does under the read loop's dispatch (Huly QB-1278).
     * @details For code that runs a member function of this component's protocol OUTSIDE the read loop -- from
     *          `on(event::pending_write&&)` or `on(event::eos&&)`, from a timer, from a call the application makes --
     *          when application code can be reached from it: with no pass, a `clear_protocols()` made there destroys
     *          the protocol whose member function is still running. Hold the pass across that call:
     *          `const auto pass = this->protocol_pass();`. Passes nest, with each other and with the read loop's
     *          dispatch; the protocols a clear retired end when the outermost of them returns, the dispatch flag
     *          set while they end, as for any retired protocol. Nothing else changes under a pass: the component
     *          is still dispatched, and its teardown is not held. A pass is one call's scope -- an automatic object
     *          of the function that runs the protocol, never kept and never held across a coroutine's suspension:
     *          it holds a reference to its component, not a share, and retires every clear for as long as it lives.
     *          The pass of an object derived from `destructible_in_handlers` is a frame of it too
     *          (`detail::protocol_list::framed_pass`): what the call it is held across runs may destroy the object, and
     *          the pass then reads nothing of it as it ends.
     */
    [[nodiscard]] auto
    protocol_pass() noexcept {
        if constexpr (detail::destructible_object<_Derived>) {
            using framed = detail::protocol_list::framed_pass<&io::_protocol_list, &io::_on_message, io, detail::handler_destructible::frame>;
            return framed{*this, Derived};
        } else
            return detail::protocol_list::pass<&io::_protocol_list, &io::_on_message, io>{*this};
    }

    [[nodiscard]] IProtocol *
    protocol() noexcept {
        return _protocol; // never null; "no protocol set" is the NoProtocol sentinel → compare against no_protocol()
    }

    [[nodiscard]] IProtocol const *
    protocol() const noexcept {
        return _protocol; // never null (NoProtocol sentinel when none set)
    }

    /**
     * @brief Starts bidirectional asynchronous I/O operations.
     * @details Sets the transport to non-blocking mode and starts listening for read events (`EV_READ`).
     *          Resets any previous disconnection reason (`_reason = 0`) and system error (`_system_error = 0`).
     *          Write events (`EV_WRITE`) are automatically enabled when data is published via `publish()` or `operator<<`
     *          -- and at once when `out()` already holds data published before `start()` (Huly QB-202).
     *          Where the system refuses that mode nothing is read or written, and the loop's next dispatch ends the component
     *          with the error of the refusal (Huly QB-1414).
     *
     * @note **Usage:** This method should be called after setting up the transport (e.g., after `connect()` or `accept()`)
     *       and optionally setting a protocol via `switch_protocol()`. Once started, the component will automatically
     *       read data from the transport and process messages through the active protocol, and write buffered data
     *       when the transport becomes writable.
     *
     * @note **Reusing the object for its next connection.** Not while a `disconnect()` is pending: its `dispose()` is
     *       deferred to this watcher's next dispatch, and a `start()` before it cancels it -- the restart clears the
     *       event `disconnect()` fed and `_reason` is zeroed, so `on(event::disconnected&&)` never runs. Not from inside
     *       `on(event::disconnected&&)` either: on a standalone client `dispose()` stops the watcher as soon as that
     *       handler returns. Both are debug assertions. Clear what the previous connection left with
     *       `reset_for_reconnect()` before installing the next transport (Huly QB-202): `dispose()` has ended the
     *       previous one -- closed, or handed to the loop that closes it after its peer (Huly QB-1060, QB-1270): the
     *       object holds no descriptor of the previous connection, and the next one never waits for it.
     *
     * @note **Actor Integration:** When used within a `qb::Actor`, this is typically called in `onInit()` or after
     *       establishing a connection. The component will then automatically trigger `on(event::io&)` events
     *       for both read and write readiness, which are handled by the derived class's event handlers.
     *
     * @note **Example Usage:**
     * @code
     * class MyClient : public qb::Actor, public qb::io::use<MyClient>::tcp::client<> {
     * public:
     *   qb::io::async::task<bool> onInit() override {
     *     // Set up protocol before starting
     *     this->template switch_protocol<MyProtocol>(*this);
     *
     *     // Connect to server
     *     if (this->transport().connect_v4("127.0.0.1", 8080) < 0) {
     *       co_return false;
     *     }
     *
     *     // Start bidirectional I/O
     *     this->start();
     *
     *     // Send initial message
     *     *this << "Hello!" << MyProtocol::end;
     *     co_return true;
     *   }
     *
     *   void on(MyProtocol::message &&msg) {
     *     // Handle incoming messages
     *   }
     * };
     * @endcode
     */
    void
    start() noexcept {
        // The reuse contract (Huly QB-202), checked where a violation is still visible: a pending
        // disconnect() would be cancelled by the restart below (its EV_UNDEF cleared, `_reason`
        // zeroed), and a start() made from on(event::disconnected&&) is undone by the stop() that
        // dispose() runs as soon as that handler returns. Debug-only; both are caller errors.
        assert(!(_reason != 0 && !_is_disposed)
               && "io::start() while a disconnect() is pending: its dispose() has not run yet -- wait for "
                  "on(event::disconnected&&)");
        if constexpr (!detail::component_t<_Derived>::has_server)
            assert(!(_is_disposed && this->_async_event.is_active())
                   && "io::start() from inside dispose(): the watcher is stopped as soon as "
                      "on(event::disconnected&&) returns");
        // Never arm a watcher on an invalid fd: on POSIX `ev_io_start(fd<0)` writes into `anfds[-1]` (the debug assert is
        // compiled out in release → OOB, CWE-787). start() is "begin I/O on a connected transport"; if the transport is not
        // open, no-op. Gated on native_handle() (== is_open() here — sys__socket: `fd != invalid_socket`), NOT is_open(),
        // to keep the async transport surface minimal (native_handle/read/write/set_nonblocking/close).
        const auto handle = detail::component_of(Derived).transport().native_handle();
        if (unlikely(handle == qb::io::invalid_socket))
            return;
        // The reading stays where it stands: a suspension made before this start -- in a constructor, or under a
        // stop() -- holds from it (start_events()), and it ends with the connection, never with a start. So does the
        // dispatch flag: it is the read pass's own, set when it begins and cleared at each of its exits, and a
        // start() made from one of its handlers must not lower the guard under it -- the loop that handler then
        // ran dispatched the component again, under its own onMessage() (Huly QB-1278).
        // What an object left of a datagram as it ended is that datagram's sender's: dropped here with the protocol's partial
        // state, never the head of the next datagram's frame (Huly QB-1381). Not under one of its own handlers: the datagram
        // under dispatch goes on.
        if constexpr (detail::resets_input_per_read<_Derived> && qb_drops_incomplete_frames<_Derived>()) {
            if (!_on_message)
                __drop_incomplete_frame__();
        }
        _is_disposed  = detail::started_again<detail::component_t<_Derived>::has_server>(_is_disposed);
        _reason       = 0;
        _system_error = 0;
        ++_starts;
        if (_lingering && _protocol->ok()) [[unlikely]]
            end_linger(); // another connection's bound: one that waits for its peer has a protocol that ended (Huly QB-1424)
        if constexpr (detail::tls_io<_Derived>)
            _tls_arm = false; // an empty arm a stop() dropped, as it drops the watcher's writability
        if constexpr (detail::answers_what_it_took<_Derived>)
            detail::output_access::seal(Derived); // what was built before this start leaves alone (Huly QB-1284)
        if (!detail::made_nonblocking(detail::component_of(Derived).transport())) [[unlikely]]
            return detail::end_refused_start(this->_async_event, _system_error);
        _nonblocking = true; // what the end of its transport knows (detail::end_transport): no second call
        // What was published before start() leaves now (Huly QB-202): publish() asked for EV_WRITE on
        // a stopped watcher, and arming EV_READ alone overwrote it -- a command a reconnecting client
        // re-issued during the disconnect, or a session constructor's greeting, then waited for the
        // NEXT publish() to leave. A start() with nothing to write arms EV_READ alone, as before.
        // A TLS read that waited to write when the object was stopped waits for writability alone (start_events()).
        this->_async_event.start(handle, start_events());
        if constexpr (detail::holds_input<decltype(qb_input_holder())>) {
            if (qb_input_holder()->held_input() != 0 && takes_held_input()) [[unlikely]]
                this->_async_event.feed_event(EV_READ); // what it already holds is read from here: a restart, a transport taken over
        }
        if (_read_paused == detail::read_retained) [[unlikely]]
            slice_retained_from_loop(); // a resume made while stopped, or whose dispatch a stop() dropped: asked again
        if constexpr (detail::tls_io<_Derived>) {
            if (_tls_read_due) [[unlikely]]
                feed_held_input(); // the resume was made while stopped
        }
        if constexpr (detail::asks_write_passes<_Derived>) {
            if (!in_message_dispatch()
                && detail::datagram_transport(Derived).head_writes_on()) // queued before this start: no writability may come
                detail::ask_write_pass(Derived, this->_async_event);
        }
    }

    /**
     * @brief Ensures the I/O watcher is listening for read events: adds `EV_READ` if not set, and feeds it for what the transport holds.
     */
    void
    ready_to_read() noexcept {
        if (!(this->_async_event.events & EV_READ)) {
            if (reading_paused())
                return; // reading is suspended (`pause_reading()`): `resume_reading()` is what reads again
            if constexpr (detail::tls_io<_Derived>) {
                // A TLS read that waits to write (writability alone, protocol ok) reads again once that write leaves
                // (Huly QB-1270): OpenSSL reads nothing before it, and readability watched meanwhile would dispatch the
                // read again on every pass while input is queued.
                if ((this->_async_event.events & EV_WRITE) && _protocol->ok())
                    return;
            }
            this->_async_event.set(this->_async_event.events | EV_READ);
            feed_held_input(); // reading resumes: what the transport holds is read from here, as from start()
        }
    }

    /**
     * @brief Suspends READING: from this call no message is handed to the protocol until `resume_reading()`.
     * @details Called from the handler of a message, that message is the last of its read pass: it is consumed
     *          whole, and what follows it in the buffer -- the rest of what one read brought -- stays there. Called
     *          from anywhere else, no message is delivered from then on. Readability is no longer watched, so a peer
     *          that keeps sending fills the socket's buffer and is slowed down by its own transport; writing goes on.
     *          `stop()` is another thing: it stops the watcher whole -- nothing is written either --, and a read pass
     *          under way still goes to its end.
     *
     *          The contract (Huly QB-1270):
     *          - `ready_to_read()` has no effect while reading is suspended; `resume_reading()` is what reads again.
     *          - The suspension lasts until `resume_reading()`, or until the connection ends: `dispose()` clears it
     *            once `on(event::disconnected&&)` has returned, and so does `reset_io_state()`. `start()` neither
     *            makes nor ends one -- a `pause_reading()` made
     *            before the first `start()`, in a session's constructor, holds from that start, and a `stop()` and a
     *            `start()` under a suspension leave it --; it asks again for the slice a resume had asked for, when
     *            a `stop()` dropped that dispatch or the resume was made while stopped. A transport another
     *            component takes over (`extractSession()`, a WebSocket upgrade) starts there unsuspended -- without
     *            what this component had retained, which stays in its buffer as any input it had not consumed.
     *          - `close_after_deliver()` and the lingering close that follows it go through a suspension -- with
     *            nothing queued the close watches for its peer's end as a component that reads does --, and
     *            `disconnect()` ends the connection as it always does. What the suspension retained is then never
     *            delivered: it stays in the buffer as any input that was not consumed does, for the object's
     *            destruction or its `reset_for_reconnect()`, which clears the suspension too.
     *          - A peer that closes is learned of at the next write or at the resume, not before: nothing watches
     *            the socket for the application meanwhile. An inactivity timeout bounds that wait.
     *          - Over TLS a handshake under way -- the first, or a renegotiation that had begun -- is read until it
     *            completes, and the application data those reads bring stays in the buffer, up to the read cap, which
     *            ends the connection as it always does. Nothing else is read, whatever this side writes meanwhile: a
     *            renegotiation the peer asks for under the suspension waits for the resume, its request unread, and
     *            so does the read that follows a record OpenSSL had held. A renegotiation asked for before the
     *            suspension that has not begun, OpenSSL still holding a record, waits for the resume too, or for this
     *            side's next write, which begins it.
     *          - A component with no protocol in place is ended by the first readiness dispatched to it, as it
     *            always was: a suspension keeps that away over TCP, where nothing is watched, not over TLS, whose
     *            handshake is read. Install the protocol before `start()`.
     *          Not for a datagram transport, whose every read is one datagram: the call does not compile there.
     *
     *          The usual shape is one request at a time: the handler of a request calls `pause_reading()` and starts
     *          its work, and whatever completes that work calls `resume_reading()` -- the next request, already in the
     *          buffer or still in the socket, is then handed to the protocol from the loop.
     */
    void
    pause_reading() noexcept
    requires(!detail::resets_input_per_read<_Derived>)
    {
        const auto cut_short = in_message_dispatch() ? detail::read_retained : detail::read_flowing; // the pass under way ends here
        _read_paused         = static_cast<std::uint8_t>(_read_paused | detail::read_suspended | cut_short);
        suspend_read_interest();
    }

    /**
     * @brief Resumes the reading `pause_reading()` suspended; no effect when it is not suspended.
     * @details Readability is watched again. What the suspension retained -- octets in the buffer the protocol has not
     *          seen, octets a TLS session already holds -- is handed to the protocol FROM THE LOOP, in the dispatch this
     *          call asks for, before anything is read again: never from inside this call, whoever makes it. A suspension
     *          that retained nothing asks for no dispatch: the head of a message the protocol has seen waits for the
     *          octets that follow it, and no handler is called for it again. A peer
     *          that closed meanwhile is seen after that, once. Called from the handler that suspended, before it
     *          returns, the read pass simply goes on -- a protocol's destructor is not that handler: called by one
     *          while the retired protocols end, it asks the loop too.
     */
    void
    resume_reading() noexcept
    requires(!detail::resets_input_per_read<_Derived>)
    {
        if (!reading_paused())
            return;
        _read_paused = static_cast<std::uint8_t>(_read_paused & detail::read_retained);
        resume_read_interest();
    }

    /// Whether reading is suspended (`pause_reading()`), `resume_reading()` not called since.
    [[nodiscard]] bool
    reading_paused() const noexcept {
        return (_read_paused & detail::read_suspended) != 0;
    }

    /**
     * @brief Checks if the I/O component is currently listening for read events.
     * @return true if `EV_READ` is set in the event watcher, false otherwise: `stop()` and `disconnect()` leave it as it is.
     *
     * @note **Usage:** This method can be used to check the current state of the I/O component
     *       without modifying it. It's useful for debugging, logging, or conditional logic.
     *
     * @note **Example Usage:**
     * @code
     * if (this->is_reading()) {
     *   QB_LOG_DEBUG("I/O component is actively reading");
     * } else {
     *   QB_LOG_DEBUG("I/O component is not reading (not started yet, or paused)");
     * }
     * @endcode
     */
    [[nodiscard]] bool
    is_reading() const noexcept {
        return (this->_async_event.events & EV_READ) != 0;
    }

    /**
     * @brief Ensures the I/O watcher is listening for write events (`EV_WRITE`).
     * @details Modifies the event watcher flags to include `EV_WRITE` if not already set. A datagram object whose
     *          queue's head writes on (`transport::udp::head_writes_on()`) also asks its loop for one write pass at its
     *          next iteration: Linux may never report its socket writable (Huly QB-1284). Not from the
     *          handler of a message: the write half of the dispatch that called it follows.
     * @note Despite the name suggesting a query, this method modifies state by enabling write event monitoring.
     */
    void
    ready_to_write() noexcept {
        // The head is asked about BEFORE the watch, and the watch is the last thing done on the way that asks
        // nothing: the two tests keep nothing across the loop's call, so this function needs no frame of its own
        // (single-stepped, clang arm64: with the watch first, four instructions more a statement outside a
        // handler, five more a request answered). What the head's question buys: a datagram named to an AF_UNIX
        // destination is written at the loop's next iteration, with no wait for a writability Linux may never report.
        if constexpr (detail::asks_write_passes<_Derived>) {
            if (unlikely(!in_message_dispatch() && detail::datagram_transport(Derived).head_writes_on())) {
                watch_writability();
                detail::ask_write_pass(Derived, this->_async_event);
                return;
            }
        }
        watch_writability();
    }

private:
    /// Whether the dispatch of a message is on the stack: its write half follows, and writes what is queued from it.
    /// Not while the retired protocols END: the flag is raised around that too, by a pass that may be no dispatch
    /// at all (`protocol_pass()`), and nothing follows a destructor (what one published was asked no
    /// pass). The test `resume_read_interest()` makes.
    [[nodiscard]] bool
    in_message_dispatch() const noexcept {
        return _on_message && !_protocol_list.ending();
    }

    /// Writability watched: what `ready_to_write()` does, less the write pass a datagram object may ask of its loop
    /// there.
    void
    watch_writability() noexcept {
        if (!(this->_async_event.events & EV_WRITE)) {
            this->_async_event.set(this->_async_event.events | EV_WRITE);
        } else if constexpr (detail::tls_io<_Derived>) {
            // Writability watched already, readability not: a TLS read waits to write (watch_write_for_read()), and
            // the write pass that comes is asked for too -- an empty arm earns its eos (Huly QB-1270). Kept aside,
            // not in the watcher: readability watched would dispatch the read again on every pass. A component
            // whose reading is suspended is marked here too, for nothing: the write pass it asked for lowers the
            // mark with the eos it earns, and `tls_took_nothing()` asks the transport, not the mark, which it is.
            if (unlikely(!(this->_async_event.events & EV_READ)))
                _tls_arm = true;
        }
    }

public:
    /**
     * @brief Checks if the I/O component is currently listening for write events.
     * @return true if `EV_WRITE` is set in the event watcher, false otherwise: `stop()` and `disconnect()` leave it as it is.
     *
     * @note **Usage:** This method can be used to check the current state of the I/O component
     *       without modifying it. It's useful for debugging, logging, or conditional logic.
     *
     * @note **Example Usage:**
     * @code
     * if (this->is_writing()) {
     *   QB_LOG_DEBUG("I/O component is actively writing");
     * } else {
     *   QB_LOG_DEBUG("I/O component is not writing (nothing is left to write)");
     * }
     * @endcode
     */
    [[nodiscard]] bool
    is_writing() const noexcept {
        return (this->_async_event.events & EV_WRITE) != 0;
    }

    /**
     * @brief Checks if the I/O component is connected and ready for operations.
     * @return true if not disposed and no disconnection reason is set, false otherwise.
     *
     * @note **Usage:** This method indicates whether the component is in a valid operational state.
     *       A component is considered connected if it hasn't been disposed and no disconnection
     *       has been initiated (either explicitly via `disconnect()` or due to an error).
     *
     * @note **Example Usage:**
     * @code
     * if (this->is_connected()) {
     *   // Safe to perform operations
     *   this->switch_protocol<MyProtocol>(*this);
     *   *this << "Hello!" << MyProtocol::end;
     * } else {
     *   QB_LOG_WARN("Component is disconnected, cannot perform operations");
     * }
     * @endcode
     *
     * @note This method does not check the underlying transport state (e.g., socket validity).
     *       It only checks the internal state flags. The component may still be in the process
     *       of disconnecting even if this returns true momentarily.
     */
    [[nodiscard]] bool
    is_connected() const noexcept {
        return !_is_disposed && _reason == 0;
    }

    /**
     * @brief Checks if there is pending data to be read from the input buffer.
     * @return true if the protocol indicates there is data available in the input buffer, false otherwise.
     *
     * @note **Usage:** This method checks if there is unprocessed data in the input buffer that
     *       the protocol has not yet consumed. This is useful for determining if more data needs
     *       to be read or if the buffer is empty.
     *
     * @note **Example Usage:**
     * @code
     * if (this->has_pending_read()) {
     *   QB_LOG_DEBUG("Input buffer contains " << this->in().size() << " bytes of unprocessed data");
     *   // The protocol may need more data to complete a message, or there may be multiple messages
     * } else {
     *   QB_LOG_DEBUG("Input buffer is empty or all data has been processed");
     * }
     * @endcode
     *
     * @note This method requires a valid protocol (`_protocol != nullptr` and `_protocol->ok() == true`).
     *       If no protocol is set or the protocol is invalid, this method returns false.
     */
    [[nodiscard]] bool
    has_pending_read() const noexcept {
        return _protocol->ok()
               && detail::asked<detail::operation::pending_read>(static_cast<_Derived const &>(*this)).pendingRead()
                      > 0; // sentinel ok()==false ⇒ no data
    }

    /**
     * @brief Checks if there is pending data to be written to the output buffer.
     * @return true if there is data in the output buffer waiting to be sent, false otherwise.
     *
     * @note **Usage:** This method checks if there is buffered data that has not yet been written
     *       to the underlying transport. This is useful for determining if the output buffer
     *       is empty or if there is data waiting to be flushed.
     *
     * @note **Example Usage:**
     * @code
     * *this << "Message 1" << Protocol::end;
     * *this << "Message 2" << Protocol::end;
     *
     * if (this->has_pending_write()) {
     *   QB_LOG_DEBUG("Output buffer contains " << this->out().size() << " bytes waiting to be sent");
     *   // The data will be written automatically when the transport becomes writable
     * } else {
     *   QB_LOG_DEBUG("All data has been written to the transport");
     * }
     * @endcode
     */
    [[nodiscard]] bool
    has_pending_write() const noexcept {
        return detail::asked<detail::operation::pending_write>(static_cast<_Derived const &>(*this)).pendingWrite() > 0;
    }

    /**
     * @brief Gets the maximum allowed message size for DoS protection.
     * @return The current maximum message size in bytes.
     *
     * @note **Usage:** This method returns the configured maximum message size limit.
     *       Messages exceeding this size will cause the protocol to be marked as invalid
     *       and trigger a disconnection with `reason = -2` (Message too large).
     *
     * @note **Default:** The default value is `QB_MAX_MESSAGE_SIZE` (100 MiB unless the build defines it).
     *       This can be changed at runtime via `set_max_message_size()`.
     *
     * @note **Example Usage:**
     * @code
     * std::size_t current_limit = this->max_message_size();
     * QB_LOG_INFO("Current message size limit: " << current_limit << " bytes");
     * @endcode
     */
    [[nodiscard]] std::size_t
    max_message_size() const noexcept {
        return _max_message_size;
    }

    /**
     * @brief Sets the maximum allowed message size for DoS protection.
     * @param size Maximum message size in bytes. Must be greater than 0.
     *
     * @note **Usage:** This method allows configuring the maximum message size limit at runtime.
     *       Messages exceeding this size will cause the protocol to be marked as invalid
     *       and trigger a disconnection with `reason = -2` (Message too large).
     *
     * @note **Security:** Setting a very large value may expose the application to DoS attacks
     *       via oversized messages. Setting it too small may cause legitimate large messages
     *       to be rejected. Choose a value appropriate for your application's needs.
     *
     * @note **Example Usage:**
     * @code
     * // Set a custom limit of 5MB
     * this->set_max_message_size(5 * 1024 * 1024);
     *
     * // Or use a smaller limit for a specific use case
     * this->set_max_message_size(1024 * 1024); // 1MB
     * @endcode
     */
    void
    set_max_message_size(std::size_t size) noexcept {
        _max_message_size = size;
    }

    /**
     * @brief Gets the disconnection reason code.
     * @return The reason code for disconnection. Returns `0` if no disconnection has been initiated.
     *
     * @note **Usage:** This method returns the reason code that was set via `disconnect()` or
     *       automatically set by the framework when an error occurs. Common values:
     *       - `0`: No disconnection initiated (normal state)
     *       - `1`: User-initiated disconnect
     *       - `> 0`: Reserved for application-specific use (e.g., `qbm-http` uses 0-5)
     *       - `-1`: Protocol error (automatic, from qb-io)
     *       - `-2`: Message too large (DoS protection, automatic)
     *       - `-3`: Buffer size limit exceeded (DoS protection, automatic)
     *       - `-4`: One of its handlers threw (`handler_error`, automatic, Huly QB-1283)
     *
     * @note **Example Usage:**
     * @code
     * if (this->disconnection_reason() != 0) {
     *   QB_LOG_WARN("Disconnection reason: " << this->disconnection_reason());
     * }
     * @endcode
     */
    [[nodiscard]] int
    disconnection_reason() const noexcept {
        return _reason;
    }

    /**
     * @brief Gets the system error code from the last I/O operation.
     * @return The error kept as the error of the call that ended the connection: the system's (errno), or after a TLS
     *         failure the TLS marker, `qb::io::ssl::failure_marker` -- no system error to read in `std::system_category()`.
     *
     * @note **Usage:** a number for diagnostics, `0` when none. What ended the connection is the event's `error_code` --
     *       the system's error, or what TLS recorded (`transport().tls_failure()`, readable after the end) --: read it there.
     *
     * @note **Example Usage:**
     * @code
     * void on(qb::io::async::event::disconnected &&event) {
     *   if (event.error_code) // the system's error, or what TLS recorded; its text, OpenSSL's reason
     *     QB_LOG_WARN("Connection lost: " << event.error_code.message() << ' ' << event.message);
     * }
     * @endcode
     */
    [[nodiscard]] int
    system_error() const noexcept {
        return _system_error;
    }

    /**
     * @brief Stops I/O operations without triggering disconnection cleanup.
     * @details Stops the event watcher and pauses all I/O operations, but does not call `dispose()`
     *          or trigger `event::disconnected`. This allows the component to be restarted later
     *          via `start()` without going through the full disconnection/reconnection cycle.
     *
     * @note **Usage:** This method is useful for temporarily pausing I/O operations (e.g., during
     *       maintenance, rate limiting, or when waiting for external conditions). Unlike `disconnect()`,
     *       this does not mark the component as disposed, so it can be resumed by calling `start()` again.
     *
     * @note **Example Usage:**
     * @code
     * // Temporarily pause I/O operations
     * this->stop();
     *
     * // Later, resume operations
     * this->start();
     * @endcode
     *
     * @note **Difference from `disconnect()`:** `disconnect()` initiates a full cleanup cycle
     *       and triggers `event::disconnected`, while `stop()` only pauses operations and can be resumed.
     *       The write pass a datagram object asked of its loop is dropped with the watcher: `start()` asks again.
     */
    void
    stop() noexcept {
        if constexpr (detail::asks_write_passes<_Derived>)
            detail::withdraw_write_pass(Derived); // nothing of a stopped object stays on its loop
        this->_async_event.stop();
    }

    /**
     * @brief Gets the total number of bytes read from the transport.
     * @return The cumulative count of bytes read since the component was created.
     *
     * @note **Usage:** This counter is incremented each time data is successfully read from the transport.
     *       It's useful for monitoring, statistics, and debugging purposes.
     *
     * @note **Example Usage:**
     * @code
     * std::size_t total_read = this->bytes_read();
     * QB_LOG_INFO("Total bytes read: " << total_read);
     * @endcode
     */
    [[nodiscard]] std::size_t
    bytes_read() const noexcept {
        return _bytes_read;
    }

    /**
     * @brief Gets the total number of bytes written to the transport.
     * @return The cumulative count of bytes written since the component was created.
     *
     * @note **Usage:** This counter is incremented each time data is successfully written to the transport.
     *       It's useful for monitoring, statistics, and debugging purposes.
     *
     * @note **Example Usage:**
     * @code
     * std::size_t total_written = this->bytes_written();
     * QB_LOG_INFO("Total bytes written: " << total_written);
     * @endcode
     */
    [[nodiscard]] std::size_t
    bytes_written() const noexcept {
        return _bytes_written;
    }

    /**
     * @brief Gets the total number of messages successfully processed.
     * @return The cumulative count of messages that have been successfully parsed and processed.
     *
     * @note **Usage:** This counter is incremented each time a complete message is successfully
     *       processed by the protocol. It's useful for monitoring message throughput and statistics.
     *
     * @note **Example Usage:**
     * @code
     * std::size_t msg_count = this->messages_processed();
     * QB_LOG_INFO("Messages processed: " << msg_count);
     * @endcode
     */
    [[nodiscard]] std::size_t
    messages_processed() const noexcept {
        return _messages_processed;
    }

    /**
     * @brief Requests connection closure after all pending output data is delivered.
     * @details Marks the current protocol as invalid (`_protocol->not_ok()`): nothing more is read for it.
     *          Once the remaining output is written, `event::eos` reports the delivery, and then:
     *          - a **server-associated session** (one a server accepted) closes *after its peer*: its
     *            sending side is shut down -- the peer reads everything delivered, then EOF -- and what the
     *            peer still sends is read and dropped until it closes, the socket fails, or linger()
     *            elapses (2 s by default); then `dispose()` runs and the server releases the session
     *            (Huly QB-1089). Closing at once, as it did until 3.3, closed a socket with unread input,
     *            which TCP turns into a reset, and a reset can destroy what was just delivered before the
     *            peer reads it: on Windows it drops data received and not yet read, and everywhere the
     *            peer's next send fails. `set_linger(qb::duration::zero())` restores the immediate close.
     *          - any other object disposes at once, and its descriptor is closed after the peer all the same: by
     *            its thread's loop, within linger() or 16 MiB read, whichever comes first (`detail::end_transport`,
     *            Huly QB-1270); a linger() of zero closes it at once -- but a datagram object keeps its socket as it is,
     *            and an acceptor its own.
     *
     *          On a server session this is the call that lets a peer that is STILL SENDING read your last bytes --
     *          an upload answered early, a request refused: the output is delivered first, then the peer is read
     *          for linger(), a bound in time alone. `disconnect()` stays an abort: called before or during the
     *          linger, it disposes at the next dispatch. During the linger it ends it: that session has had its
     *          wait, and its socket closes with it. Before it, what the session still has queued is dropped with
     *          it and its socket closed at once -- an error reply behind output the peer has not taken is not
     *          delivered: there the bound on resources wins over delivery -- and a connection ended with nothing
     *          queued is closed after the peer by the loop, which also stops at 16 MiB read
     *          (`detail::close_after_peer`): a peer that goes on sending into a connection `disconnect()` ended
     *          is reset. A TLS session tells its peer first -- one close_notify, never awaited, after the delivered
     *          bytes and before the half-close (`tcp::ssl::socket::close_notify()`) -- unless it drops queued output.
     */
    void
    close_after_deliver() noexcept {
        // Mark the protocol not-ok so the write path disposes once pending output is flushed.
        // Unconditional: NoProtocol::not_ok() is a no-op, so on the shared sentinel this does nothing
        // (it stays immutable / thread-safe) — no `== no_protocol()` guard needed.
        _protocol->not_ok();
        _closes_clean = true; // no error of the protocol's: 0 is told, as at the end of a delivery
        // A component whose reading is suspended may be watching nothing (`pause_reading()`): nothing would dispatch
        // it again, and with nothing queued this close waited for ever. Readability, as a component that reads
        // watches it -- the read pass is off from here, so it serves the close alone: the peer's end, or its next
        // octets, end the connection as they do for any other. With something watched -- output queued, an empty
        // arm, a TLS read that waits to write -- the write pass that comes takes the close from there. A watcher
        // that is stopped keeps what is set here for nothing: `start()` computes the same (`start_events()`).
        if (reading_paused() && !(this->_async_event.events & (EV_READ | EV_WRITE)))
            this->_async_event.set(EV_READ);
    }

    /**
     * @brief Sets the bound of a close after the peer: how long a server session that called
     *        close_after_deliver() waits, once its output is delivered, for its peer to close (Huly QB-1089),
     *        and how long the loop waits for the peer before it closes the descriptor of a connection this
     *        object ended itself -- a standalone object's, and a session's whose disconnect(), or framing
     *        error, found nothing left to write (`dispose()`, Huly QB-1270).
     * @param bound The longest wait; zero or less closes at once -- when the output is delivered, as before 3.3,
     *        and in `dispose()` -- which resets a peer whose bytes are unread (TLS 1.3 session tickets until a dispatch
     *        reads them). The default is 2 s. Set it before the connection ends: a close in progress keeps its bound.
     */
    void
    set_linger(qb::duration bound) noexcept {
        _linger = bound;
    }

    /**
     * @brief The bound set_linger() set (2 s by default).
     */
    [[nodiscard]] qb::duration
    linger() const noexcept {
        return _linger;
    }

    /**
     * @brief Whether this session is in a lingering close: its close_after_deliver() output is delivered, its
     *        sending side shut down, and it waits for its peer to close (Huly QB-1089). A lingering session is closing,
     *        never open work: it reads nothing for its protocol, and output published to it fails and ends the linger.
     */
    [[nodiscard]] bool
    lingering() const noexcept {
        return _lingering;
    }

    /**
     * @brief Abandons a lingering close without ending the connection: its bound is released and nothing
     *        follows from it. For an owner that takes the transport over -- `io_handler::extractSession`
     *        calls it -- and finds it half-closed (Huly QB-1089). A no-op when not lingering.
     */
    void
    cancel_linger() noexcept {
        end_linger();
    }

    /**
     * @brief Publishes data to the output buffer and ensures write readiness.
     * @tparam _Args Types of data to publish.
     * @param args Data arguments to stream into the component's `out()`.
     * @return Reference to the component's `out()` buffer: the RAW buffer, which admits nothing (no
     *         write-buffer cap, no disconnection check) -- chain with `operator<<`, or pass every
     *         operand to this one call.
     * @details The component's `out()` is named ONCE a publish at most, and for none that is refused (Huly QB-1284;
     *          `detail::output_access`). A STREAM component's: a datagram component (`transport::udp`) has the
     *          overload below, which returns the datagram, as `output<>::publish()` says.
     *
     *          What is appended to the raw `out()` instead asks NOTHING of the loop. Built by the handler of a message,
     *          it is written by the write half of that dispatch, which watches writability for what the socket did not
     *          take of it -- a partial send -- as for anything a write pass leaves queued (Huly QB-1284: the
     *          rest waited for the connection's next read, in 3.3 and before). Anywhere else -- a timer, another
     *          object's handler -- call `ready_to_write()` after it.
     *
     *          The write-buffer cap ends the component (`buffer_overflow`) on every transport, wherever the cap is
     *          met: a queue already at it, a stream's operands that pass it, and on a datagram transport each operand
     *          its queue has no room for and the record a publish with no operand would begin past it -- refused,
     *          nothing queued for it; until 3.4 the component stayed connected there, and every publish after it was
     *          refused the same, in silence (Huly QB-1284). A stream transport's operands are
     *          appended in order: one that throws leaves those before it in the buffer -- qb's own `qb::json` is put
     *          whole or not at all.
     */
    template <typename... _Args>
    inline auto &
    publish(_Args &&...args) {
        // Compiled where a handler of the class calls it: above a function that the class declares below that handler, and
        // that has no type yet. out()'s is needed here, as in 3.3.0; the rest is asked in qb_publish().
        constexpr bool own = [] {
            if constexpr (
                requires { typename std::type_identity_t<decltype(&_Derived::out)>; }
                || requires(_Derived &object, char const octet) { object.out() << octet; })
                return detail::class_operations::declared<detail::operation::out, _Derived>();
            else
                return false;
        }();
        if constexpr (own)
            return qb_publish<std::remove_reference_t<decltype(Derived.out())>, true>(std::forward<_Args>(args)...);
        else
            return qb_publish<std::remove_reference_t<decltype(detail::component_of(Derived).out())>, false>(std::forward<_Args>(args)...);
    }

    /**
     * @brief Publishes ONE DATAGRAM on a datagram transport (`transport::udp`): what this call and the `<<` chained to
     *        what it returns append, whole or not at all -- as `output<>::publish()` says (Huly QB-1284,
     *        `detail::datagram_builder`). The answer to a datagram a handler is given begins a datagram of its own:
     *        the read that delivered it sealed what came before, and the expression seals at its beginning. The
     *        expression must not contain a `co_await`, nor an operand that runs the loop: the datagram may be split
     *        where the loop ran (`output<>::publish()`). Await into a local first -- and save the source before: every
     *        read that delivers makes its sender the destination, so after a suspension the destination is the sender
     *        of the LAST datagram read: `auto to = getSource(); auto v = co_await f(); setDestination(to);
     *        *this << a << v;` -- `to` a COPY (`const auto &to` names the object's own source, which every read
     *        rewrites), and the object's destination from then on, until its next read that delivers: what a timer or
     *        another coroutine publishes meanwhile goes to `to`. Where the destination must stay what it is,
     *        `publish_to(to, data, size)` then `ready_to_write()`.
     * @details What a handler queues through what asks nothing of the loop -- `publish_to()`, the transport's
     *          `publish(data, size)`, a raw `out()` build -- leaves with the write half of its
     *          dispatch: every datagram, 64 a pass at most, what is left written before the next read (all but
     *          the first waited for the object's next read). Outside the dispatch of a message nothing asks for them:
     *          `ready_to_write()` after them.
     * @tparam _Args The datagram's operands, in order; none BEGINS a datagram, for what is chained.
     * @return The datagram as it is being built, a prvalue that ends with the full expression -- or with the scope of
     *         the name it is bound to (`auto &&d` or `auto d`; `const auto &d`, which takes no `<<` and delays its
     *         end; never `auto &d`), past a second `<<` as well --: chain `<<` to it.
     * @note In a class over this base and `transport::udp` the name `publish` alone is found in both:
     *       `async::udp::server` / `client` bring this one into their scope, and a class of an application's own writes
     *       `using qb::io::async::io<Mine>::publish;` (`output<>::publish()`).
     */
    template <typename... _Args>
    requires detail::answers_what_it_took<_Derived>
    detail::datagram_builder<io, _Derived>
    publish(_Args &&...args) {
        return detail::datagram_builder<io, _Derived>::of(*this, std::forward<_Args>(args)...);
    }

    /**
     * @brief REFUSED at compile time on a datagram component: two arguments that read as the transport's `publish(data,
     *        size)`, a pointer to `char` and an integer that is no character type nor `bool` -- as `output<>`'s (Huly
     *        QB-1284): `publish("abc", 3)` would be the datagram "abc3".
     *        `qb::io::transport::udp::publish(data, size)`, in full, is the transport's; `publish() << text << number`
     *        the two operands -- and `publish(text, Protocol::end)`, a text and a character, is two operands as it is.
     */
    template <typename _Data, typename _Size>
    requires(detail::answers_what_it_took<_Derived> && detail::reads_as_data_and_size<_Data, _Size>)
    void publish(_Data &&, _Size &&) = delete;

    /**
     * @brief Publishes one operand and returns the component, so that EVERY operand of a chain
     *        `*this << a << b` passes the admission `publish()` applies to the first: the write-buffer
     *        cap, and nothing appended once the component is disconnecting (Huly QB-292).
     * @return The component (it returned the raw output buffer before 3.3, which let every operand
     *         after the first bypass both checks). A STREAM component's: a datagram component has the overload below.
     */
    template <typename T>
    _Derived &
    operator<<(T &&data) {
        publish(std::forward<T>(data));
        return Derived;
    }

    /**
     * @brief Begins ONE DATAGRAM with `data` on a datagram transport (`transport::udp`): `*this << "Response to: " <<
     *        text << Protocol::end;` is one datagram, whole or not at all, the admission applied to every operand (Huly
     *        QB-1284; `output<>::operator<<` says the same). The expression must not contain a
     *        `co_await`, nor an operand that runs the loop (`publish()` above: the source saved before an await).
     * @return The datagram as it is being built, which ends with the full expression: no longer the component, since
     *         3.4. `auto &&r` and `auto r` hold it by name, `const auto &r` too (no `<<`, its end delayed); `auto &r`
     *         does not compile (write `auto &&r`), past a second `<<` as well. An
     *         application's free `operator<<` TEMPLATE over its stream receives this component for a const operand that
     *         comes first, the datagram for one anywhere else; one for the component's own class takes the first
     *         operand alone (past it: refused at compile time), and a derived class's `operator<<` that forwards to
     *         this one publishes a datagram an operand: `output<>::operator<<` says what follows.
     */
    template <typename T>
    requires detail::answers_what_it_took<_Derived>
    QB_GNU_ALWAYS_INLINE detail::datagram_builder<io, _Derived, true>
                         operator<<(T &&data) {
        return detail::datagram_builder<io, _Derived, true>::of(*this, std::forward<T>(data));
    }

    /**
     * @brief Initiates a graceful disconnection of the I/O component.
     * @param reason An optional integer code indicating the reason for disconnection.
     *                Defaults to `1` for user-initiated disconnection. Common values:
     *                - `0`: Normal shutdown (peer closed connection)
     *                - `1`: User-initiated disconnect
     *                - `> 0`: Reserved for application-specific use (e.g., `qbm-http` uses 0-5)
     *                - `-1`: Protocol error (automatic, from qb-io)
     *                - `-2`: Message too large (DoS protection, automatic)
     *                - `-3`: Buffer size limit exceeded (DoS protection, automatic)
     *                - `-4`: One of its handlers threw (`handler_error`, automatic, Huly QB-1283)
     * @details Sets an internal flag (`_reason`) and feeds an `EV_UNDEF` event to the listener.
     *          This typically causes the `on(event::io&)` handler to enter its error path,
     *          leading to the invocation of `dispose()` for cleanup.
     *
     * @note **Actor Integration:** When used within a `qb::Actor`, calling `disconnect()` will trigger
     *       `on(event::disconnected&&)` if implemented, allowing the actor to handle the disconnection
     *       gracefully (e.g., attempt reconnection, notify other actors, or call `kill()`).
     *
     * @note This method is safe to call multiple times; subsequent calls will update the reason code
     *       but the disconnection process will only occur once.
     *
     * @note **The teardown is deferred.** `dispose()` -- and with it `on(event::disconnected&&)` -- runs when the
     *       loop next dispatches this watcher, not before `disconnect()` returns. An object reused for its next
     *       connection must let it run first (`start()` and `reset_io_state()` assert it in debug), or -- a
     *       standalone client -- complete it on the spot with `disconnect_now()` (Huly QB-202).
     *
     * @note **Reason `0` caveat.** Explicit `disconnect(0)` is remapped to
     *       `disconnect_reason::user_initiated` because `_reason == 0` is the internal
     *       sentinel for "not disconnecting". Use the `disconnect(disconnect_reason)`
     *       overload for the strongly-typed path.
     */
    void
    disconnect(int reason = 1) noexcept {
        _reason = reason ? reason : static_cast<int>(event::disconnect_reason::user_initiated);
        detail::feed_own_watcher(this->_async_event, EV_UNDEF); // dropped after the thread's loop (Huly QB-1246)
    }

    /**
     * @brief Strongly-typed overload accepting a `disconnect_reason` enum value.
     */
    void
    disconnect(event::disconnect_reason reason) noexcept {
        disconnect(static_cast<int>(reason));
    }

protected:
    /**
     * @brief Disconnects, and completes the teardown before returning whenever the io dispatch is
     *        not on the stack -- for a standalone client that must have failed its requests by then.
     * @details `disconnect()` defers `dispose()` to the watcher's next dispatch. A client that is ITSELF
     *          the io of every connection it opens cannot leave it pending: a connect() completing first
     *          (libev invokes pending watchers last-in, first-out) restarts the watcher, which drops the
     *          event `disconnect()` fed, and the teardown -- `on(event::disconnected&&)` included -- never
     *          runs (Huly QB-202). Called from inside this object's message loop (a protocol handler, with
     *          the io dispatch on the stack), the teardown cannot run there: the event it fed runs it right after
     *          that dispatch returns, in the same pass, before any connect() can complete. It never runs a loop pass,
     *          so no other watcher, deferred callback or coroutine runs under the caller -- which a nested
     *          `EVRUN_NOWAIT` pass would do.
     * @pre A standalone client: a server-associated session's `dispose()` hands it to its server
     *      (compile-time error). Not from this object's other io hooks (`on(event::pending_read&&)`,
     *      `on(event::eof&&)`, `on(event::eos&&)`, `on(event::pending_write&&)`): the dispatch that called
     *      them continues after they return. A hook `dispose()` calls that throws is contained and logged
     *      there, so this stays `noexcept` (Huly QB-256).
     */
    void
    disconnect_now(int reason = static_cast<int>(event::disconnect_reason::user_initiated)) noexcept {
        static_assert(!detail::component_t<_Derived>::has_server,
                      "io::disconnect_now(): standalone clients only -- a server-associated session's dispose() "
                      "hands it to its server");

        disconnect(reason);
        if (!_on_message)
            dispose();
    }

private:
    friend class listener::RegisteredKernelEvent<event::io, io>;
    friend class detail::protocol_list; // protocols_ended()

    /**
     * @brief Processes messages from the input buffer using the protocol.
     * @return true if processing succeeded, false if an error occurred.
     * @details When close_after_deliver() was called during message processing,
     *          this defers disposal until all pending output data has been flushed.
     *          What a handler throws through its protocol is contained here (Huly QB-1283): logged, and a connection
     *          ends -- the reason set (`handler_error`), as by a `disconnect()` the handler made: the message flushed, the
     *          pass ended. A datagram object -- one socket for every peer -- goes on: the rest of this datagram is
     *          dropped, and the pass ends with it.
     *          A throw ends the pass, so the `try` stands around its loop, which is a function of its own: in a function
     *          that holds a `try`, MSVC keeps in memory, at each message, every value that lives across it.
     */
    bool
    process_messages() noexcept {
        std::size_t to_flush = __nothing__; // of the message whose handler runs
        // An object its handlers may destroy (`destructible_in_handlers`): the mark of its frame, read before they run.
        [[maybe_unused]] const auto mark = []([[maybe_unused]] auto &object) {
            if constexpr (detail::destructible_object<_Derived>)
                return detail::frame_mark{object};
            else
                return 0;
        }(Derived);
        try {
            return process_messages(to_flush);
        } catch (...) {
            if constexpr (detail::destructible_object<_Derived>) {
                if (mark.destroyed()) [[unlikely]] {
                    detail::log_handler_destroyed_its_object("on(message)");
                    return false;
                }
            }
            if constexpr (detail::resets_input_per_read<_Derived>) {
                if (!_reason) {
                    detail::drop_datagram_on_handler_exception(Derived, *this->_protocol);
                    to_flush    = __nothing__;
                    _on_message = false;
                } else // the handler disconnect()ed it before it threw: that end stands
                    detail::log_handler_exception("on(message)", "the datagram object ends: its handler disconnected it first");
            } else
                detail::end_on_handler_exception(*this, "on(message)");
        }
        return __end_pass__(to_flush);
    }

    static constexpr std::size_t __nothing__ = 0; /**< No message to flush: a message has one octet or more. */

    /// The loop of `process_messages()`, without a `try`: kept out of line with MSVC, which can inline it into the function
    /// that holds the `try`. What a handler throws leaves it, `to_flush` saying what the message has to flush.
#if defined(_MSC_VER) && !defined(__clang__)
    QB_NOINLINE
#else
    QB_GNU_ALWAYS_INLINE
#endif
    bool
    process_messages(std::size_t &to_flush) {
        _on_message     = true;
        std::size_t ret = this->_protocol->getMessageSize();
        while (ret != 0) {
            // onMessage() may switch_protocol() (handshake → upgrade) or even clear_protocols() (retired: destroyed
            // once this read pass returns, QB-1278). The OLD protocol's should_flush() governs flushing the bytes of THIS
            // message, and it is a per-protocol invariant (no setter is ever called after construction): read here, before
            // the handler, it leaves nothing of the old protocol to read after it.
            auto *const protocol              = this->_protocol;
            const auto  frame_exceeds_pending = [&]() noexcept {
                if constexpr (detail::resets_input_per_read<_Derived>) {
                    if (!protocol->ok())
                        return true; // the framer refused the datagram, whatever size it answered with (Huly QB-1381)
                }
                if (!protocol->should_flush()) {
                    to_flush = __nothing__;
                    return false;
                }
                to_flush = ret;
                if constexpr (requires {
                                  detail::component_of(Derived).in();
                                  detail::asked<detail::operation::pending_read>(Derived).pendingRead();
                              })
                    return ret > detail::asked<detail::operation::pending_read>(Derived).pendingRead();
                else
                    return false;
            };
            // Security check: prevent DoS via oversized messages, before asking the transport how many bytes are available.
            if (unlikely(ret > _max_message_size || frame_exceeds_pending())) {
                if constexpr (detail::resets_input_per_read<_Derived>)
                    return __refused_datagram__();
                else {
                    this->_protocol->not_ok();
                    _system_error = 0;
                    _reason       = -2; // Message too large (DoS protection)
                    _on_message   = false;
                    return false;
                }
            }
            if constexpr (detail::destructible_object<_Derived>) {
                // An object its handlers may destroy (`destructible_in_handlers`): its frame's mark, read before the
                // handler; set as it returns, this returns at once -- its caller tests the mark too.
                const detail::frame_mark mark{Derived};
                protocol->onMessage(ret);
                if (mark.destroyed()) [[unlikely]]
                    return false;
            } else
                protocol->onMessage(ret);
            ++_messages_processed; // Update statistics: message successfully processed
            // One branch for what ends the pass here: a reason, a suspension of reading -- and the CURRENT protocol's end, or
            // its drop by onMessage() (clear_protocols() with no replacement), after which _protocol is the NoProtocol
            // sentinel, whose ok() is false: no per-message null check. The attribute, not `unlikely()`: clang and MSVC lay
            // a block out by it alone.
            if ((_reason | _read_paused) != 0 || !this->_protocol->ok()) [[unlikely]]
                return __end_pass__(to_flush);
            __consume__(to_flush);
            ret = this->_protocol->getMessageSize();
            if (ret != 0 && lost_its_transport()) [[unlikely]]
                break; // asked where another message waits: none is given to an object whose handler closed its transport
        }
        _on_message = false;
        // A framer that rejects its input invalidates itself and answers 0 -- a zero-length size
        // header, a malformed frame start -- which ends the loop above like "need more bytes". Seen
        // here, on the event that carried the bad bytes, or the connection would wait for another
        // event that a silent peer never sends (Huly QB-293). The verdict is the in-loop one: output
        // already published for earlier messages is delivered first, as for close_after_deliver().
        if (likely(this->_protocol->ok()))
            return true;
        if (lost_its_transport())
            return true; // refused, what followed the message whose handler closed it: its caller ends the pass
        if constexpr (detail::resets_input_per_read<_Derived>) {
            // The framer's own refusal, here alone: the protocol was usable when it was asked, and no handler has run since.
            if (!_reason && this->_protocol != no_protocol())
                return __refused_datagram__();
        }
        return __end_pass__(__nothing__);
    }

    /// The protocol refused the datagram: dropped, and the pass goes on to its end (`detail::drop_refused_datagram()`).
    /// @return What `process_messages()` returns.
    bool
    __refused_datagram__() noexcept {
        detail::drop_refused_datagram(Derived, *this->_protocol);
        _on_message = false;
        return true;
    }

    /// Flushes the message whose handler returned, `to_flush` octets, or nothing. A program's own `flush()` is called for a
    /// message alone; qb's does nothing for `__nothing__`, and the loop has no test of it.
    QB_GNU_ALWAYS_INLINE void
    __consume__(std::size_t const to_flush) noexcept {
        if constexpr (!requires {
                          requires detail::flushes_an_input_stream<decltype(&detail::asked_t<detail::operation::flush, _Derived>::flush)>;
                      }) {
            if (to_flush == __nothing__) [[unlikely]]
                return;
        }
        detail::asked<detail::operation::flush>(Derived).flush(to_flush);
    }

    /// The end of a pass whose message, `to_flush` octets, is still in the buffer -- or none --: a reason is set, the
    /// protocol ended, or the handler of the message suspended reading (`pause_reading()`). That message is then the last of
    /// the pass, consumed whole, and what follows it stays in the buffer for the resume: neither an error nor an end. A
    /// message that suspends AND ends the protocol ends it.
    /// @return What `process_messages()` returns.
    QB_NOINLINE QB_COLD bool
    __end_pass__(std::size_t const to_flush) noexcept {
        if constexpr (detail::resets_input_per_read<_Derived>) {
            // The protocol refused the message it was handed (`IProtocol::refuse_message()`, Huly QB-1423): no message processed.
            if (!_reason && detail::datagram_refusal::in_on_message(*this->_protocol)) {
                --_messages_processed;
                return __refused_datagram__();
            }
        }
        if (to_flush != __nothing__)
            detail::asked<detail::operation::flush>(Derived).flush(to_flush);
        const bool ends = _reason || !this->_protocol->ok();
        // A session whose server ended under this handler is over (`detail::server_end_access`): whatever it still has
        // queued, nothing is written and no other handler of it is called -- the pass ends as failed, and its dispose()
        // returns at once. Read here alone, where a reason already ended the pass.
        if constexpr (detail::component_t<_Derived>::has_server) {
            if (_reason && _is_disposed) [[unlikely]] {
                _on_message = false;
                return false;
            }
        }
        if (ends && detail::asked<detail::operation::pending_write>(Derived).pendingWrite()) {
            if (!lost_its_transport()) // else nothing is watched: its caller ends the pass
                this->ready_to_write();
            _on_message = false;
            return true;
        }
        _on_message = false;
        if (ends && !_reason && !_closes_clean) {
            _system_error = 0;
            _reason       = -1; // Protocol error / protocol gone
        }
        return !ends;
    }

    /**
     * @brief Handles post-read processing (eof, pending_read events), then, on a datagram transport, drops the
     *        incomplete frame the datagram ended with.
     */
    void
    handle_post_read() {
        if constexpr (qb::has_on<_Derived, event::pending_read> || qb::has_on<_Derived, event::eof>) {
            // What the handler throws is contained here (Huly QB-1283) -- a connection ends (`handler_error`), a
            // datagram object goes on: unwound to the listener, it skipped what the caller does after this -- the
            // input a TLS transport holds fed again -- and the session could wait for a readiness that never comes.
            const auto pendingRead = detail::asked<detail::operation::pending_read>(Derived).pendingRead();
            if (pendingRead) {
                if constexpr (qb::has_on<_Derived, event::pending_read>) {
                    detail::run_session_handler<detail::after_throw_of<_Derived>>(*this, "on(event::pending_read)", [this, pendingRead] {
                        auto evt__pending_read = event::pending_read{pendingRead};
                        Derived.on(std::move(evt__pending_read));
                    });
                }
            } else {
                if constexpr (qb::has_on<_Derived, event::eof>) {
                    detail::run_session_handler<detail::after_throw_of<_Derived>>(*this, "on(event::eof)", [this] {
                        auto evt__eof = event::eof{};
                        Derived.on(std::move(evt__eof));
                    });
                }
            }
        }
        // A datagram carries whole frames (Huly QB-303). What the protocol left is an incomplete frame of THIS
        // datagram's sender, just reported as `pending_read`; kept, it became the head of the next datagram's
        // frame -- another sender's, answered to that sender. Dropped here with the protocol's partial state -- or, for
        // an object its handlers may destroy (`destructible_in_handlers`), by on(event::io) once it has read its mark.
        if constexpr (qb_drops_incomplete_frames<_Derived>() && !detail::destructible_object<_Derived>)
            __drop_incomplete_frame__();
    }

    /// Drops what the protocol left of a read: the octets of an incomplete frame, with the protocol's partial state. That
    /// state goes at the end of every datagram, one with nothing left too (Huly QB-1381): a protocol that takes a frame's
    /// header off the buffer (`size_as_header`) keeps in itself alone what the header said.
    void
    __drop_incomplete_frame__() noexcept {
        const bool left = detail::asked<detail::operation::pending_read>(Derived).pendingRead() != 0;
        if (left)
            detail::asked<detail::operation::reset_input>(Derived).in().reset();
        if constexpr (detail::resets_input_per_read<_Derived>)
            this->_protocol->reset();
        else if (left)
            this->_protocol->reset();
    }

    /**
     * @brief The dispatch's write failed for the SOCKET -- not one datagram's refusal --: its error is what the object
     *        ends with, and the socket is shut down and closed at its end whoever ended the object (`dispose()`), as at
     *        every end a socket error makes. An object that also ended ITSELF in that dispatch -- a handler that answers,
     *        then calls `disconnect()`; a `close_after_deliver()` drain -- kept a socket the system had refused or
     *        disconnected: told its own reason alone, or a clean end with the datagram still queued, and, started again
     *        on that socket, every send failed or was dropped for ever, never told (Huly QB-1284).
     *        A datagram socket is kept only by an object that ended itself on a socket nothing refused. The rule is the
     *        async base's, on every transport: a STREAM object's drain whose write was refused did not deliver, and is
     *        told the write's error, where 3.3.0 told a clean end. The loop's kill sets the same
     *        (`error:`); a read that fails needs nothing more: it runs with no reason and a protocol ok, its end closes
     *        the socket, and `error:` tells its own error, a kill or not. The error set is the
     *        mark: no other path sets `_system_error` before the end. Out of line and cold: on failure paths alone.
     * @return false, what the failing dispatch answers.
     */
    QB_NOINLINE QB_COLD bool
    refused_for_good() noexcept {
        _system_error = qb::io::socket::get_last_errno();
        return false;
    }

    /// The output queue emptied on a live connection. Restore the read watch before telling the handler.
    bool
    drained(int interest) noexcept {
        this->_async_event.set(interest);
        if constexpr (qb::has_on<_Derived, event::eos>) {
            // A throw ends a connection, a datagram object goes on (Huly QB-1283).
            detail::run_session_handler<detail::after_throw_of<_Derived>>(*this, "on(event::eos)", [this] {
                auto evt__eos = event::eos{};
                Derived.on(std::move(evt__eos));
            });
        }
        return true;
    }

    /// A reason, an ended protocol or a change in read state. Keep the distinction off the ordinary drain path.
    QB_NOINLINE QB_COLD bool
    interrupted_drain() noexcept {
        if (_reason || !_protocol->ok())
            return drained_to_an_end();
        return drained(read_interest());
    }

    /**
     * @brief A datagram object's write pass ended on its budget with datagrams left: they are written before the object
     *        reads again (Huly QB-1284). A handler may queue more than a pass writes -- `datagrams_a_pass` --: read
     *        again at once, the object queued a request's answers at every pass and wrote a budget of them, its queue
     *        growing with the number of requests, up to its cap and the object's end.
     * @details The reads are suspended for ONE iteration of the loop, and it is the object's own next pass, asked of
     *          that loop here, that gives them back (`detail::write_pass::ask_holding()`): its fire watches
     *          readability again whatever the system reports of the socket and whatever the queue has become, then
     *          feeds the pass, which suspends them in its turn if it ends on its budget too. So the passes that
     *          follow are write passes, one an iteration -- the loop's other watchers are served between two --, and
     *          nothing but the loop running is needed for the object to read again. Writability stays watched
     *          meanwhile for a head with no AF_UNIX name, as before: where the system reports it, it comes with the
     *          fire, for one pass. For a head named to an AF_UNIX destination nothing is watched meanwhile, as before.
     *          When the request cannot be made nothing is suspended: writability is watched beside the reads, as in
     *          3.3.0. Without the request -- Windows, where a datagram socket is UDP over IP -- the reads wait for
     *          the writability the system reports, as they did. Only while the writes succeed: a pass the socket
     *          refuses watches readability again at once (`read_under_a_refusal()`), and so does one that met a
     *          `write()` taking nothing (`write_on_in_this_pass()`, which calls this for a budget alone). An object
     *          that is ending has no budget, and nothing is asked of it: the test below is for a watcher stopped
     *          behind its object.
     */
    QB_NOINLINE QB_COLD void
    write_before_the_next_read() noexcept {
        if (!is_connected())
            return;
        int watched = EV_WRITE;
        if constexpr (detail::asks_write_passes<_Derived>) {
            if (!detail::ask_write_pass(Derived, this->_async_event, false, &io::reads_again, this)) {
                watch_writability();
                return;
            }
            if (detail::datagram_transport(Derived).head_writes_on())
                watched = EV_NONE;
        }
        if (this->_async_event.events != watched)
            this->_async_event.set(watched);
    }

    /// The socket refused a datagram object's write (a would-block), or its `write()` took nothing, or the pass that
    /// held its reads is due: the object reads again, whatever is queued -- a write that cannot be made never
    /// suspends the reads (`write_before_the_next_read()` had). Readability as a drain restores it: none under
    /// `pause_reading()`, none while `close_after_deliver()` drains.
    /// @return Whether readability is watched again by this call.
    QB_NOINLINE QB_COLD bool
    read_under_a_refusal() noexcept {
        if (!(this->_async_event.events & EV_READ) && _protocol->ok()) {
            if (const int interest = read_interest()) {
                this->_async_event.set(this->_async_event.events | interest);
                return true;
            }
        }
        return false;
    }

    /// `read_under_a_refusal()` for the object's own pass, which calls it through the request its transport keeps
    /// (`detail::write_pass::ask_holding()`): `reader` is this object.
    static bool
    reads_again(void *const reader) noexcept {
        return static_cast<io *>(reader)->read_under_a_refusal();
    }

    /**
     * @brief The rest of a datagram object's write pass, after a first write that left datagrams queued, and the watch
     *        for what the pass leaves in its turn (Huly QB-1284). Out of line: one request, one answer never comes here.
     * @details A pass that ends on its BUDGET, every write having taken its datagram, writes before the object reads
     *          again (`write_before_the_next_read()`). A pass that met a `write()` taking NOTHING -- one of a
     *          component's own -- left a queue that no budget explains: nothing waits behind it. The object reads on,
     *          or again when a budget had suspended its reads, and writability is watched as a publish asks, as
     *          before: that `write()` is called at each one the system reports -- once a pass, `queued_before` telling
     *          a first call that took nothing --, and the reads are served between two (they were suspended for as
     *          long as it took nothing: for good).
     * @return The pass's last answer, for `handle_write()`.
     */
    QB_NOINLINE QB_COLD int
    write_on_in_this_pass(int written, std::size_t const queued_before) noexcept(noexcept(qb_write(Derived))) {
        bool took_nothing = false;
        written           = detail::write_on<base_io_t>(Derived, this->_async_event, written, _bytes_written,
                                                        _reason != 0 || !this->_async_event.is_active(), &took_nothing, queued_before);
        if (written >= 0 && detail::asked<detail::operation::pending_write>(Derived).pendingWrite() != 0) {
            if (!took_nothing)
                write_before_the_next_read();
            else if (is_connected()) {
                bool has_its_pass = false; // the one `detail::write_on()` asked of the loop, for a head that writes on
                if constexpr (detail::asks_write_passes<_Derived>)
                    has_its_pass = detail::datagram_transport(Derived).head_writes_on() && detail::write_pass_access::of(Derived);
                if (!has_its_pass && !(this->_async_event.events & EV_WRITE))
                    watch_writability();
                read_under_a_refusal();
            }
        }
        return written;
    }

    /**
     * @brief Handles write operations and post-write events.
     * @param restore_read Set when the caller can restore readability after checking for a stopped watcher.
     * @return true if write succeeded, false if an error occurred.
     * @details Inlined at the one call in on(event::io). A separate frame for the write costs a second
     *          set of register saves on a write-only wakeup (measured on clang and g++ on x86-64).
     */
    QB_GNU_ALWAYS_INLINE bool
    handle_write(bool &restore_read) noexcept {
        // A datagram object's queue before the write: what tells a `write()` that took nothing from one that sent an
        // empty datagram, at its first call (`detail::write_on()`).
        [[maybe_unused]] std::size_t queued_before = 0;
        if constexpr (detail::built_on_the_datagram_transport<_Derived>)
            queued_before = detail::asked<detail::operation::pending_write>(Derived).pendingWrite();
        auto raw_ret = qb_write(Derived);
        if constexpr (detail::built_on_the_datagram_transport<_Derived>) {
            // A datagram the system refused for itself -- its size, its destination, the network --, retired by the
            // transport (Huly QB-1284): written as nothing, and the queue goes on. It ended the object, deaf to every
            // other peer for one that could not be reached.
            if (unlikely(raw_ret == qb::io::ErrDatagramDropped))
                raw_ret = 0;
            // What is queued behind it is written on, in this pass; the whole queue when the object is ENDING -- a
            // handler that answers in several statements, then calls `disconnect()` or `stop()`: no pass follows.
            if (unlikely(raw_ret >= 0 && detail::asked<detail::operation::pending_write>(Derived).pendingWrite() != 0))
                raw_ret = write_on_in_this_pass(raw_ret, queued_before);
        }
        if constexpr (detail::tls_io<_Derived>) {
            if (unlikely(_tls_held) && raw_ret > 0)
                tls_held_flushed();
        }
        // A TLS write pass that took nothing is looked at here too, in the same test (`< 1` for `< 0`): what OpenSSL
        // waits for then may be the peer (Huly QB-1270, tls_took_nothing()).
        if (unlikely(raw_ret < (detail::tls_io<_Derived> ? 1 : 0))) {
            if constexpr (detail::tls_io<_Derived>) {
                if (raw_ret == 0 && tls_took_nothing())
                    return true;
            }
            if (raw_ret < 0) {
                if (qb::io::socket::not_send_error(qb::io::socket::get_last_errno())) {
                    if constexpr (detail::tls_io<_Derived>)
                        _tls_held = true; // OpenSSL holds the record the error met, as for a full socket
                    // Writability alone, never `ready_to_write()`: a datagram kept for a would-block asks its loop for
                    // no pass at its next iteration -- it would come back at every one (Huly QB-1284) --,
                    // and for a later try when its head writes on: no writability may come for it, and the peers
                    // that filled the buffer may have read by then.
                    watch_writability();
                    if constexpr (detail::resets_input_per_read<_Derived>)
                        read_under_a_refusal(); // a write that cannot be made never suspends the reads
                    if constexpr (detail::asks_write_passes<_Derived>) {
                        if (detail::datagram_transport(Derived).head_writes_on())
                            detail::ask_write_pass(Derived, this->_async_event, true);
                    }
                    return true;
                }
                return refused_for_good(); // the socket's own refusal, whatever ended the object
            }
        }
        auto ret = static_cast<std::size_t>(raw_ret);

        _bytes_written += ret;

        if (!detail::asked<detail::operation::pending_write>(Derived).pendingWrite()) {
            // An empty arm made before or while a TLS read waited to write (Huly QB-1270): drained() answers it.
            if constexpr (detail::tls_io<_Derived>)
                _tls_arm = false;
            if ((_reason | _read_paused) != 0 || !_protocol->ok()) [[unlikely]]
                return interrupted_drain();
            if constexpr (!qb::has_on<_Derived, event::eos>) {
                restore_read = true;
                return true;
            } else
                return drained(EV_READ);
        } else {
            // Output left queued: writability is watched for it, on EVERY transport -- and readability with it, but
            // under a suspension of the reading. A TLS write that waited for the peer dropped writability, and so did a
            // handshake the read drove (tls_took_nothing(), tls_read_drives()); a TLS read that waited to write in the
            // first handshake dropped readability (watch_write_for_read()).
            if constexpr (detail::tls_io<_Derived>) {
                if ((this->_async_event.events & (EV_READ | EV_WRITE)) != (EV_READ | EV_WRITE))
                    rearm_queued_output();
            } else {
                // Any other transport: what this write left may have NO asker. After a read's dispatch nothing watches
                // writability for what the handler queued through what asks nothing of the loop -- a raw `out()` build
                // on any transport, `publish_to()` and `publish(data, size)` on a datagram's. A STREAM's write is one
                // send, which may take PART of the queue (a positive count: a would-block returned above, and watches
                // by itself). What was left waited for the object's next read: for ever from a peer that reads its
                // answer before it sends anything more (Huly QB-1284: before 3.4 too). Writability is watched for it,
                // as a publish asks -- the mask alone, whatever readability is watched: none under `pause_reading()`
                // --, and the drain watches `read_interest()` alone again. `close_after_deliver()` sets no reason: its
                // drain is watched here. Not for an object that is ENDING: the event its `disconnect()` fed disposes
                // it when the loop next dispatches it, in this same pass, whatever is queued, so a watch would change
                // the watcher's mask for a write that is never made. (It would drop nothing: `set()` modifies the
                // watcher in place, and the fed event stays pending -- `output<>`'s writability STARTS its watcher,
                // which is why that base asks nothing of an ending object.) Tested first: writability already watched
                // -- every pass an EV_WRITE readiness asked for -- costs this path one test.
                // A DATAGRAM object's pass has written on (`detail::write_on()`), and what it leaves has its watch
                // from there, out of line: `write_on_in_this_pass()`, the only way here for such an object.
                if constexpr (!detail::built_on_the_datagram_transport<_Derived>) {
                    if (!(this->_async_event.events & EV_WRITE) && is_connected())
                        watch_writability();
                }
            }
            if constexpr (qb::has_on<_Derived, event::pending_write>) {
                // A throw ends a connection, a datagram object goes on (Huly QB-1283).
                detail::run_session_handler<detail::after_throw_of<_Derived>>(*this, "on(event::pending_write)", [this] {
                    auto evt__pending_write = event::pending_write{detail::asked<detail::operation::pending_write>(Derived).pendingWrite()};
                    Derived.on(std::move(evt__pending_write));
                });
            }
        }
        return true;
    }

    /**
     * @brief Internal I/O event handler for read and write readiness.
     * @param event The `event::io` that triggered (`event._revents` holds `EV_READ` and/or `EV_WRITE`).
     * @details
     * This is the central dispatch for I/O events, delegating to helper methods
     * to reduce complexity: `process_messages()`, `handle_post_read()`, and `handle_write()`.
     * Over TLS it waits for what OpenSSL waits for (Huly QB-1270): a read that must write first (`read_wants_write()`)
     * watches writability alone, and the write pass makes the read again; an empty arm made before or during it earns its
     * `eos`, the read's writability none. A handshake under way after the first (`rehandshaking()`) is driven by the
     * read, whose application data OpenSSL takes from a read alone: output queued waits for its end. A write that waits
     * for the peer (`write_wants_read()`) watches readability alone, and the read pass makes the write again; a write
     * pass that leaves output queued watches both. A plain transport compiles none of it.
     */
    QB_GNU_ALWAYS_INLINE void
    on(event::io const &event) {
        qb_reads_what_it_counts<_Derived>();
        qb_writes_what_it_counts<_Derived>();
        // Keep a strong reference to prevent UAF when process_messages() triggers
        // extractSession() (e.g. WebSocket upgrade), which can destroy *this before
        // onMessage() / eof() / handle_post_read() finish executing.
        // Stored as shared_ptr<void> so it works when _Derived inherits from
        // enable_shared_from_this<Base> where Base != _Derived (e.g. HTTP CRTP sessions).
        // For an object with no shared owner, use a scalar as in frame_for(). Even an empty shared_ptr
        // made clang reserve and clear a slot on every dispatch.
        constexpr bool has_owner = qb::has_shared_from_this<_Derived> || requires { detail::component_of(Derived).shared(); };
        [[maybe_unused]] std::conditional_t<has_owner, std::shared_ptr<void>, int> _self_guard{};
        // What the class's own `shared()` returns, held beside the server's reference: the object that contains a
        // standalone client, which alone knows its owner, or what a session shares its life with.
        constexpr bool names_owner =
            !qb::has_shared_from_this<_Derived> && detail::class_operations::declared<detail::operation::shared, _Derived>();
        [[maybe_unused]] std::conditional_t<names_owner, std::shared_ptr<void>, int> _named_guard{};
        bool ok = false; // Declare early to avoid goto bypassing initialization
        // An object its handlers may destroy (`destructible_in_handlers`): every return of a handler below -- or of a
        // function that ran one -- is tested against this frame's mark before anything of the object, its protocol or
        // `event` is read. Nothing for any other object. At function scope too, above every goto target.
        [[maybe_unused]] const auto frame = detail::frame_for(Derived);

        if (_on_message) {
            // Refused. Under a read pass, what the component itself asked this dispatch for is made good when the
            // handler returns: the slicing loop tests a disconnection, goes on after a resume, and the read's end
            // feeds held input again -- not a readiness the loop reported by itself, which a level-triggered
            // backend reports again. Under the end of retired protocols nothing follows: the list keeps what was
            // refused and hands it back (protocols_ended()). The loop's error under a read pass needs no keeping: the
            // nested dispatch rewrote the event this one was handed, its watcher's own: the test after the read meets it.
            static_assert(detail::protocol_list::told<base_io_t>, "befriend detail::protocol_list: it calls protocols_ended()");
            _protocol_list.dispatch_refused(detail::refused_for(event._revents));
            return;
        }

        if constexpr (qb::has_shared_from_this<_Derived>) {
            try {
                _self_guard = Derived.shared_from_this();
            } catch (std::bad_weak_ptr const &) {
            }
        } else if constexpr (requires { detail::component_of(Derived).shared(); }) {
            _self_guard = detail::component_of(Derived).shared();
        }
        if constexpr (names_owner)
            _named_guard = Derived.shared();

        if (_reason) [[unlikely]]
            goto error;

        if (event._revents == EV_WRITE) // an isolated write: no read to serve nor error to process; handshake, handlers follow
            goto write_ready;
        if (!_protocol->ok()) // the sentinel's too: no read. Unhinted: `[[likely]]` on `EV_READ && ok()` made `read_served:` cold
            goto read_served;
        if (event._revents & EV_READ) [[likely]] {
            constexpr const std::size_t invalid_ret = static_cast<std::size_t>(-1);

            // A resumed pass processes what the suspension retained, without a second transport read.
            std::size_t ret = invalid_ret;
            if (_read_paused != detail::read_flowing) [[unlikely]] {
                const auto outcome = suspended_read();
                if constexpr (detail::destructible_object<_Derived>) {
                    if (frame.destroyed()) [[unlikely]]
                        return;
                }
                switch (outcome) {
                    case detail::suspended_dispatch::returned:
                        goto dispatched;
                    case detail::suspended_dispatch::closed: // `input<>`'s answer: here the loop is this dispatch's own
                        goto closed;
                    case detail::suspended_dispatch::failed:
                        goto error;
                    case detail::suspended_dispatch::served:
                        ok = true;
                        goto read_served;
                    case detail::suspended_dispatch::resumed:
                        goto slice_input;
                }
            }

            ret = static_cast<std::size_t>(detail::asked<detail::operation::read>(Derived).read());
            if (unlikely(ret == invalid_ret)) {
                if (qb::io::socket::not_recv_error(qb::io::socket::get_last_errno())) {
                    if constexpr (detail::tls_io<_Derived>) {
                        if (qb::detail::tls_part(detail::component_of(Derived).transport()).read_wants_write()) {
                            watch_write_for_read();
                            goto dispatched;
                        }
                    }
                    // A writability reported with it is served, as if it had come alone -- a socket the application shut
                    // for receiving (Linux, every backend: readable for good, its read would block) or for sending
                    // (macOS, poll: POLLHUP alone, handed as both) wrote nothing, the loop coming back for ever (Huly
                    // QB-1284; 3.3.0 the same). A stream object there now writes, meets EPIPE and ends.
                    if (event._revents & EV_WRITE)
                        goto read_served;
                    goto dispatched;
                }
                goto error;
            }
            if constexpr (detail::resets_input_per_read<_Derived>) {
                // One datagram taken off the socket and dropped -- longer than what a read keeps, or refused by the system
                // for itself (Huly QB-1284): never the end of an object that serves every peer. A served dispatch, as a
                // suspended read's: its write half runs -- returned from here, a run of datagrams it drops kept every answer
                // queued, the socket readable again at each pass and the read first. The next datagram
                // comes at the next readiness.
                if (unlikely(ret == static_cast<std::size_t>(qb::io::ErrDatagramDropped))) {
                    ok = true;
                    goto read_served;
                }
            }

            // Check for buffer size limit exceeded (DoS protection)
            if (unlikely(ret == static_cast<std::size_t>(-2))) {
                _system_error = 0;
                _reason       = -3; // Buffer size limit exceeded (DoS protection)
                goto error;
            }

            // Update statistics
            _bytes_read += ret;
            // Retired protocols end once the dispatch has returned (QB-1278); the dispatch first, in a statement of its own.
        slice_input:
            if constexpr (detail::destructible_object<_Derived>) {
                const bool alive = process_messages(); // false for an object its handler destroyed: the mark is read then
                if (!alive && frame.destroyed()) [[unlikely]]
                    return;
                // The protocols it retired end under the frame: false for an object one of their destructors destroyed.
                ok = _protocol_list.end_framed_dispatch<&io::_protocol_list, &io::_on_message, detail::frame_mark>(alive, *this);
                if (!ok && frame.destroyed()) [[unlikely]]
                    return;
            } else {
                const bool alive = process_messages();
                ok               = _protocol_list.end_dispatch<&io::_protocol_list, &io::_on_message>(alive, *this);
            }
            // The object is there. Its transport may not be: no other handler of it is called then, nor is anything read,
            // written or asked of its watcher, whose number may be another object's by now (Huly QB-1424).
            if (lost_its_transport()) [[unlikely]]
                goto closed;
            if (!ok)
                goto error;

            detail::asked<detail::operation::eof>(Derived).eof();
            handle_post_read();
            if constexpr (detail::destructible_object<_Derived>) {
                if constexpr (detail::declares_one_of<_Derived, event::pending_read, event::eof>) {
                    if (frame.destroyed()) [[unlikely]] // by the handler handle_post_read() ran
                        return;
                }
                if constexpr (qb_drops_incomplete_frames<_Derived>())
                    __drop_incomplete_frame__(); // handle_post_read()'s, past the mark
            }
            if constexpr (detail::declares_one_of<_Derived, event::pending_read, event::eof>) {
                if (lost_its_transport()) [[unlikely]]
                    goto closed;
            }
            if constexpr (detail::holds_input<decltype(qb_input_holder())> || detail::tls_io<_Derived>) {
                // A resumed pass did not read. A previous short read cannot tell us what TLS now holds.
                if (ret == invalid_ret) [[unlikely]]
                    feed_held_input();
                else
                    feed_held_input(ret);
            }
            ok = true;
        }
    read_served:

        // Drain any output that piled up during process_messages() in the same
        // invocation, instead of waiting for libev to fire a separate EV_WRITE.
        // Rationale: on bidirectional sessions where the server echoes every
        // request (or any responder pattern), each EV_READ wakeup adds N
        // messages to the output buffer. With epoll/kqueue under sustained
        // EV_READ pressure (notably SSL-over-UDS on macOS, where the kernel
        // socket buffer is much smaller than TCP loopback), EV_WRITE
        // notifications can be starved and the output buffer grows without
        // bound across many cycles, eventually triggering a hard close on the
        // peer side. Issuing a non-blocking handle_write() here keeps the
        // outgoing pipe flowing as long as the kernel has space; if the
        // socket would block (or SSL needs a renegotiation read), handle_write
        // simply leaves bytes in the buffer and the watcher's EV_WRITE registration takes over for the next round --
        // which handle_write() makes itself when the socket took PART of them and nothing had asked: a handler's raw
        // `out()` build had no such registration, and its tail waited for the next read (Huly QB-1284).
        if ((event._revents & EV_WRITE) || (ok && detail::asked<detail::operation::pending_write>(Derived).pendingWrite() > 0)) {
            // The loop's kill carries a writability: with nothing queued it writes nothing and tells no `eos` for it -- the
            // kill's own exit. A write call with an empty queue outside a kill tells `eos`, as 3.3.0.
            if (event._revents & EV_ERROR) [[unlikely]] {
                if (detail::killed_with_nothing_queued(event._revents,
                                                       detail::asked<detail::operation::pending_write>(Derived).pendingWrite())) // out of line
                    goto killed;
            }
        write_ready:
            bool restore_read = false;
            if constexpr (detail::tls_io<_Derived>) {
                // Output queued during a TLS handshake after the first: the read drives it, the output waits for its end
                // (Huly QB-1270) -- not during a close_after_deliver() drain, whose read pass is off (ok() false). The
                // queue tested first, the protocol's ok() last: a handshake is rarely under way.
                if (detail::asked<detail::operation::pending_write>(Derived).pendingWrite()
                    && qb::detail::tls_part(detail::component_of(Derived).transport()).rehandshaking() && _protocol->ok()) {
                    tls_read_drives(ok);
                    if constexpr (detail::destructible_object<_Derived> && qb::has_on<_Derived, event::pending_write>) {
                        if (frame.destroyed()) [[unlikely]]
                            return;
                    }
                    if constexpr (qb::has_on<_Derived, event::pending_write>) {
                        if (lost_its_transport()) [[unlikely]]
                            goto closed;
                    }
                    goto dispatched;
                }
            }
            if constexpr (detail::destructible_object<_Derived> && detail::declares_one_of<_Derived, event::eos, event::pending_write>) {
                // False is never the answer for an object its handler destroyed: after a handler, handle_write() returns true.
                if (!handle_write(restore_read)) [[unlikely]]
                    goto error;
                if (frame.destroyed()) [[unlikely]]
                    return;
            } else if (!handle_write(restore_read))
                goto error;
            if constexpr (detail::declares_one_of<_Derived, event::eos, event::pending_write>) {
                if (lost_its_transport()) [[unlikely]]
                    goto closed;
            }
            if (restore_read) {
                // There is no eos handler. The last user call is behind us, and changing
                // the interest mask leaves the readiness of this dispatch untouched.
                if (detail::killed_by_its_loop(event._revents)) [[unlikely]] {
                    this->_async_event.set(EV_READ);
                    goto killed;
                }
                this->_async_event.set(EV_READ);
                return;
            }
        } else if (!ok) {
            if (detail::killed_by_its_loop(event._revents)) [[unlikely]]
                goto killed;
            goto unserved;
        }

    dispatched:
        // Recheck after the last handler. An error the loop reported for a watcher it stopped ends the object --
        // what the dispatch read served and its answers written first --, whatever the read found. Only a read that
        // would block ended it, and only here: the watcher stayed stopped on every other exit, the object deaf for
        // good and never told (Huly QB-1284).
        if (!detail::killed_by_its_loop(event._revents)) [[likely]]
            return;
    killed:
        if (_system_error == 0) // else a start() the system refused (detail::end_refused_start)
            _system_error = detail::set_killed_error_of(Derived);
        goto error;
    unserved:
        // Nothing was read or written: the not-ok path, the one place a lingering close is served -- the ok
        // paths returned above and never test it (Huly QB-1089).
        if (_lingering) {
            if (linger_read(event))
                return;
            goto error;
        }
        // A read readiness that came alone while close_after_deliver() waits for its output to drain
        // (the protocol is not-ok, so the read above was skipped, and the socket was full, so no
        // EV_WRITE came with it): not an error, the delivery is still under way. Stop watching reads
        // -- the protocol will read nothing more, and a level-triggered backend would report the same
        // unread bytes on every pass -- and let EV_WRITE finish the delivery and dispose. It used to
        // fall to `error:` and dispose at once, dropping the undelivered output (Huly QB-294).
        if (!_reason && !(event._revents & EV_ERROR) && !_protocol->ok()
            && detail::asked<detail::operation::pending_write>(Derived).pendingWrite()) {
            this->_async_event.set(EV_WRITE);
            return;
        }
        // Ended outside its read loop -- not_ok(), clear_protocols(), no protocol at all --, with nothing left to deliver: the
        // reason a handler's not_ok() tells, on input<> too. A close_after_deliver() ends clean (Huly QB-1424).
        if (!_reason && !_protocol->ok() && !_closes_clean)
            _reason = static_cast<int>(event::disconnect_reason::protocol_error);
        goto error;
    closed:
        // A handler closed the transport: the object ends here, or it was let go, and its pass with it (Huly QB-1424).
        if (!ends_by_its_own_close())
            return;
    error:
        end_failed_dispatch(event);
    }

    /// Finish an error under the dispatch frame and its strong reference, when present.
    QB_NOINLINE QB_COLD void
    end_failed_dispatch(event::io const &event) {
        // No Windows would-block exemption here (Huly QB-294): a genuine would-block never reaches this
        // function -- the read and write paths return on not_recv_error() / not_send_error() first, against
        // the same last error, and a watcher its loop killed sets its own (`set_killed_error()`) --
        // so the only path that arrived here with no reason and a WSAEWOULDBLOCK
        // in the thread's last error was the graceful close of close_after_deliver(), reading a STALE
        // error some earlier call left: it returned without disposing and the session never closed.
        if (_system_error == 0) {
            // A write the socket refused set its own error (`refused_for_good()`), whatever else ended the object -- a
            // reason, a drain. A read that failed comes here with no reason and its protocol ok: its own error, a kill
            // or not, as 3.3.0 told it (tested after the kill, a reset was told
            // ENOMEM). Else the loop's kill, on every other exit that reaches here -- a drain's last write past
            // `dispatched:`, a reason --, never over a failed read's or write's own error,
            // its socket refused for good too, under a drain as anywhere. Else, a
            // protocol-initiated graceful close (close_after_deliver() marked the protocol not-ok, all output flushed)
            // is NOT a socket failure: a stale errno some earlier call left is never told.
            if (!_reason && this->_protocol->ok())
                _system_error = qb::io::socket::get_last_errno();
            else if (detail::killed_by_its_loop(event._revents)) [[unlikely]]
                _system_error = detail::set_killed_error_of(Derived);
        }
        dispose();
    }

protected:
    /**
     * @brief Disposes of resources and finalizes disconnection for the I/O component.
     * @details Ensures cleanup happens only once (via `_is_disposed`).
     *          Triggers `_Derived::on(event::disconnected&&)` (with `_reason`)
     *          or `_Derived::on(event::dispose&&)` based on derived class capabilities and server association.
     *          This is the primary cleanup point before the `async::base` destructor unregisters the watcher.
     *          A hook that throws is contained and logged (`detail::run_teardown_hook`), and the teardown
     *          completes: the watcher is stopped, or the session handed back to its server (Huly QB-256). So is a
     *          `disconnected()` of the server's that throws: the session leaves its registry all the same (Huly QB-1352).
     *
     * @note **Important: Difference between server-associated and standalone clients:**
     *       - **Server-associated clients** (`has_server = true`): Created via `accept()` on a server.
     *         The server manages the lifecycle, so we notify it via `server().disconnected(id())`, the watcher
     *         stopped first: a session somebody still holds after its dispose -- `server.session(id)` is a
     *         `shared_ptr` -- was dispatched on every loop pass until it was let go. A session that ended its own
     *         connection -- `disconnect()`, a framing error -- with everything it had queued written, or refused its client's TLS
     *         handshake (Huly QB-1414), also gives its descriptor to the loop, which closes it after the peer within linger()
     *         (`detail::end_transport`): the session is released at once all the same, and its destructor no
     *         longer closes a socket whose input is unread (Huly QB-1270). That hand-over comes BEFORE
     *         `server().disconnected(id())`: a server's override that looks the session up there finds its
     *         transport closed and no peer, as `on(event::dispose&&)` does on a standalone object -- read the
     *         peer in `on(event::disconnected&&)`.
     *         Not after a lingering `close_after_deliver()`, not for a size guard, not with a linger() of zero unless a
     *         TLS alert of its own ended it, and not with output still queued: those close with the session, and what was
     *         queued -- an error reply behind output the peer has not taken -- is dropped with it. The bound on resources
     *         wins over delivery there; `close_after_deliver()` is the path that waits for the delivery.
     *       - **Standalone clients** (`has_server = false`): Created via `connect()` for outgoing connections.
     *         These manage their own lifecycle, so we explicitly call `_async_event.stop()` to prevent
     *         further events from being processed after disconnection, then end the transport the connection
     *         ended with (`detail::end_transport`), before calling `event::dispose`. It is closed outright when
     *         the peer's EOF or a socket error ended the connection. When this object ended it -- `disconnect()`,
     *         a framing error, a TLS handshake it refused, the end of `close_after_deliver()` -- the descriptor leaves the object for its
     *         thread's loop, which shuts the sending side down -- the peer reads EOF once everything queued has
     *         left, and nothing is reset -- reads and drops what the peer still sends, and closes on its EOF, a
     *         socket error, linger() or about 16 MiB dropped; a size guard, or a linger() of zero, closes a stream at once.
     *         Either way `transport().is_open()` is false from here on (a datagram object that ended itself keeps its socket), and
     *         `on(event::dispose&&)` reads no peer from it: read the peer in `on(event::disconnected&&)`. In 3.3 the half-closed descriptor
     *         stayed in the object until its destruction or its next transport: a peer that kept writing blocked for ever,
     *         and that later close could reset away what the object had just sent (Huly QB-1270). Before 3.3 the
     *         transport was left as it was: the peer of a `disconnect()` never saw EOF, and a client whose peer
     *         hung up stayed in CLOSE_WAIT (Huly QB-1060). `on(event::disconnected&&)` still sees the transport
     *         as the connection left it -- a TLS stream that is cut takes no more output there; one installed from
     *         inside that hook is the one ended: install the next connection's after `dispose()` has returned.
     *
     * @note **Actor Lifecycle Integration:** When used within a `qb::Actor`, this method is called
     *       during the I/O component's cleanup phase. The sequence is:
     *       1. `on(event::disconnected&&)` is called if implemented, allowing the actor to handle the disconnection
     *          (e.g., attempt reconnection, notify other actors, or call `kill()` if termination is required).
     *       2. A standalone client's watcher is stopped and its transport ended (closed, or handed to the loop).
     *       3. `on(event::dispose&&)` is called if implemented, providing a final cleanup hook before destruction.
     *       4. The base class destructor unregisters the event watcher from the listener.
     *       Actors should implement `on(event::disconnected&&)` to handle connection loss gracefully.
     *
     * @warning **Self-destruction must happen ONLY in `on(event::dispose&&)`, never in
     *          `on(event::disconnected&&)`.** For a self-managed standalone client, `dispose()`
     *          still touches `this` after `on(event::disconnected&&)` returns (it stops the
     *          watcher, ends the transport and then fires `on(event::dispose&&)`), so freeing the object from
     *          `on(event::disconnected&&)` (e.g. `delete this`) leaves the rest of `dispose()`
     *          operating on freed memory (use-after-free). `on(event::dispose&&)` is the last
     *          hook and nothing in the framework touches `this` after it returns — that is the
     *          one safe place to delete a self-owned object. (Actors are unaffected: `kill()`
     *          defers destruction, so calling it from `on(event::disconnected&&)` is safe.)
     *          A standalone object derived from `destructible_in_handlers` (since 3.4) may be destroyed in
     *          `on(event::disconnected&&)` too -- and in any other of its handlers: `dispose()` then reads
     *          nothing more of it, and `on(event::dispose&&)` is not called (`qb/io/async/destructible.h`).
     */
    void
    dispose() {
        qb_has_the_server_of_its_base<_Derived>();
        if (_is_disposed)
            return;
        _is_disposed = true;

        // An object its handlers may destroy (`destructible_in_handlers`): a frame of it around the hooks below -- its
        // own when nothing of the object is on the stack (`disconnect_now()`), or the one of its stack it is under --,
        // whose mark is read as on(event::disconnected&&) returns. Nothing for any other object.
        [[maybe_unused]] const auto frame = detail::frame_for(Derived);
        if constexpr (detail::answers_what_it_took<_Derived>)
            detail::output_access::seal(Derived); // what was built before the end is never glued to what follows it
        // Who ended the connection, read before the hooks run: no reason of this object's and a protocol
        // still ok mean the peer's EOF or a socket error did -- close_after_deliver() ends with a protocol
        // that is not ok (Huly QB-1060) --, and a socket refused for good, whoever ended the object, is closed as
        // at those ends: never kept for a restart that could send nothing (`refused_for_good()`).
        [[maybe_unused]] const bool ended_by_peer = _system_error != 0 || (!_reason && this->_protocol->ok());
        // A lingering close_after_deliver() was under way (it has had its wait); all that was queued is written (TLS, below).
        [[maybe_unused]] const bool lingered = _lingering, complete = qb_all_is_written();
        end_linger(); // its bound, whatever ended it: the peer, the bound, a disconnect() (Huly QB-1089)
        detail::end_cut_stream(detail::component_of(Derived).transport(), complete); // judged before a hook can close the transport itself
        if constexpr (qb::has_on<_Derived, event::disconnected>) {
            if constexpr (detail::destructible_object<_Derived>) {
                detail::run_teardown_hook("on(event::disconnected)", frame, [this] {
                    auto evt = detail::disconnected_of(detail::component_of(Derived).transport(), _reason, _system_error);
                    Derived.on(std::move(evt));
                });
                if (frame.destroyed()) [[unlikely]]
                    return; // its destructor stopped the watcher and closed the transport, as any destruction does
            } else
                detail::run_teardown_hook("on(event::disconnected)", [this] {
                    // Its reason and the error of the call that ended the connection: the system's, or over TLS what TLS
                    // recorded -- a handshake that failed, a TLS error, a stream cut without the peer's close_notify,
                    // where a call's error is told and only there (`detail::disconnected_of`, Huly QB-1284).
                    // No reason and no error: the peer's clean end, as before.
                    // A plain transport records nothing: the event is built as it was.
                    auto evt = detail::disconnected_of(detail::component_of(Derived).transport(), _reason, _system_error);
                    Derived.on(std::move(evt));
                });
            // A session whose handler released its server ended with it: the registry told it so as it ended
            // (`detail::server_end_access`) -- its watcher stopped, its transport closed --, and nothing of a server that
            // is gone is read. Its own byte, read as the handler returns: no frame is built in a registry.
            if constexpr (detail::component_t<_Derived>::has_server) {
                if (_is_disposed == detail::ended_with_its_server) [[unlikely]]
                    return;
            }
        }
        // The connection has ended, and the suspension of its reading with it -- once the hook that is told so has
        // returned: it still reads what the reading was (`reading_paused()`), and a suspension it asks for is the dead
        // connection's too. The next connection of a reused object reads.
        reading_starts_over();
        if constexpr (detail::asks_write_passes<_Derived>)
            detail::withdraw_write_pass(Derived); // with the watcher, stopped below: nothing of the object stays on its loop

        if constexpr (detail::component_t<_Derived>::has_server) {
            // The watcher of a disposed session is stopped here, whoever ended the connection: the server releases
            // the session, but a session somebody still holds -- server.session(id) is a shared_ptr -- kept a
            // started watcher on its descriptor and was dispatched on every loop pass until it was let go, and
            // must never watch a number the loop below will close and the system hand out again (Huly QB-1270).
            this->_async_event.stop();
            // A session that ended its own connection with everything it had to say written: the server releases
            // it at once, as before, and its descriptor goes to the loop, which closes it after the peer
            // (detail::end_transport) -- the session's destructor would close it with the peer's bytes unread, a
            // reset that on Windows destroys what the peer has not read yet (Huly QB-1270). Not a session that
            // already waited for its peer (a lingering close_after_deliver(), whatever ended it), not one with output still queued
            // (dropped with the session, as before: a peer that does not read cannot hold anything), nor an "at once" (close_bound).
            // And one that ended by its own TLS alert, whatever it had queued and whatever its bound (Huly QB-1414, QB-1426).
            detail::end_cut_stream(detail::component_of(Derived).transport(),
                                   complete && qb_all_is_written()); // TLS's last word
            if constexpr (detail::has_socket_transport<_Derived> && !detail::resets_input_per_read<_Derived>) {
                const bool by_alert = detail::ended_by_alert(detail::component_of(Derived).transport());
                if (by_alert || (!ended_by_peer && !lingered && detail::asked<detail::operation::pending_write>(Derived).pendingWrite() == 0)) {
                    const qb::duration bound = detail::close_bound(false, _reason, _linger);
                    if (by_alert || bound > qb::duration::zero())
                        detail::end_transport(detail::component_of(Derived).transport(), false, complete, bound,
                                              std::exchange(_nonblocking, false));
                }
            }
            // The session has ended, whole: its watcher stopped, its transport ended or left to its destructor. Its
            // server manages its lifecycle and is told.
            using keys        = detail::registry_key;
            auto      &server = detail::component_of(Derived).server();
            const auto tell   = [](auto &told, auto &&key) noexcept(noexcept(told.disconnected(std::forward<decltype(key)>(key)))) {
                told.disconnected(std::forward<decltype(key)>(key));
            };
            if constexpr (requires { keys::at_its_end(server, Derived); })
                keys::tell_its_end(server, Derived, keys::at_its_end(server, Derived), tell); // by its key there
            else if constexpr (requires { server.disconnected(Derived.id()); }) // no registry of qb's: the class's own, as in 3.3.0
                keys::tell_its_end(server, Derived, Derived.id(), tell);
            else
                keys::tell_its_end(server, Derived, detail::component_of(Derived).id(), tell);
        } else {
            // Standalone client: must stop watcher immediately to prevent further events
            // This is critical for clients created via connect() to avoid processing events after disconnect
            this->_async_event.stop(); // Stop the watcher to prevent further events
            // ...then end the transport the connection ended with: nothing else would until the object
            // connects again or dies, and the peer would never see EOF (Huly QB-1060). A connection this object
            // ended leaves it for the loop, which closes it after the peer within linger() (Huly QB-1270).
            detail::end_transport(detail::component_of(Derived).transport(), ended_by_peer, complete && qb_all_is_written(),
                                  detail::close_bound(detail::resets_input_per_read<_Derived>, _reason, _linger),
                                  std::exchange(_nonblocking, false));
            if constexpr (qb::has_on<_Derived, event::dispose>) {
                if constexpr (detail::destructible_object<_Derived>)
                    detail::run_teardown_hook("on(event::dispose)", frame, [this] {
                        auto evt__dispose = event::dispose{};
                        Derived.on(std::move(evt__dispose));
                    });
                else
                    detail::run_teardown_hook("on(event::dispose)", [this] {
                        auto evt__dispose = event::dispose{};
                        Derived.on(std::move(evt__dispose));
                    });
            }
        }
    }

    /**
     * @brief Resets internal disconnection state so the component can be reused.
     *
     * After `dispose()` sets `_is_disposed = true`, subsequent calls to `dispose()`
     * are no-ops, preventing `on(disconnected)` from firing on the next connection drop.
     * Call this before restarting I/O on the same object (e.g. for auto-reconnect) to
     * restore a clean slate identical to the freshly-constructed state -- the dispatch flag
     * aside, which is the read pass's own: a handler that resets its component is still under one.
     *
     * @pre The old async event must be stopped and the old transport socket closed
     *      before calling this — typically done from within the reconnect setup path.
     *      Not while a `disconnect()` is pending (debug assertion): zeroing `_reason` under the
     *      event it fed makes the watcher's next dispatch skip the teardown, and the disconnection
     *      is lost (Huly QB-202).
     */
    void
    reset_io_state() noexcept {
        assert(!(_reason != 0 && !_is_disposed)
               && "io::reset_io_state() while a disconnect() is pending: its dispose() has not run yet -- wait "
                  "for on(event::disconnected&&)");
        // Not the dispatch flag: it is the read pass's own, and a handler that resets its component is still
        // under one (Huly QB-1278).
        _is_disposed  = detail::started_again<detail::component_t<_Derived>::has_server>(_is_disposed);
        _reason       = 0;
        _system_error = 0;
        reading_starts_over();
        end_linger();
    }

    /**
     * @brief Clears what the previous connection left before this object serves the next one: both
     *        buffers and the protocols.
     * @details For an object that is ITSELF the io of every connection it opens -- a client that
     *          reconnects (qbm-http's HTTP/2 client, qbm-pgsql's `Database`) rather than building a
     *          new io per connection. `dispose()` and `start()` never touch a stream's buffers: what the
     *          previous transport left unflushed in `out()` or unparsed in `in()` would otherwise be
     *          the first bytes of the next connection (measured on the HTTP/2 client: a request pushed
     *          and disconnected in the same tick went out ahead of the connection preface, and the
     *          server closed the session -- Huly QB-103). The previous connection's protocols go too
     *          (`clear_protocols()`: switch the next one in afterwards).
     *
     *          The dispose latches are left to `start()`, which clears them as the next transport goes
     *          live: until then this object is not connected, and a `disconnect()` issued while the
     *          next connection is being set up has nothing to tear down (Huly QB-202).
     *
     *          Call it where the next connection is set up, before its transport is installed -- never
     *          from inside a protocol's handler: the dispatch still flushes the message off `in()` once it has returned.
     *
     * @note A client that serializes requests straight into `out()` and lets a failing callback
     *       re-issue one during the disconnect (qbm-redis) cannot clear `out()` at reconnect -- the
     *       re-issued request is already there. It drops the dead connection's bytes where it fails
     *       their requests instead, in `on(event::disconnected&&)`, and keeps what was queued since.
     */
    void
    reset_for_reconnect() {
        detail::asked<detail::operation::reset_input>(Derived).in().reset();
        detail::asked<detail::operation::out>(Derived).out().reset();
        if constexpr (detail::destructible_object<_Derived>) {
            // An object a protocol's destructor may destroy (`destructible_in_handlers`): read again only past its mark.
            const detail::handler_destructible::frame scope{Derived};
            clear_protocols();
            if (scope.destroyed()) [[unlikely]]
                return;
        } else
            clear_protocols();
        reading_starts_over(); // nothing is retained any more: a suspension would make the next connection deaf
    }

private:
    /// The transport, as the class that says what it holds below its descriptor (`detail::holds_input`): the component's,
    /// where a class of the program's says so (`holds_input`); qb's TLS transport, whatever a class built on it
    /// declares; null for any other, whose `held_input()` is the program's. Asked here, where the base can name what its
    /// component keeps from everyone else.
    // The mark is read through `enable_if_t`: in a member of a class template, g++ 14 finds `requires { requires
    // std::bool_constant<component_type::holds_input>::value; }` false for a mark that is there, without a word.
    [[nodiscard]] QB_GNU_ALWAYS_INLINE auto
    qb_input_holder() noexcept {
        auto &component      = detail::component_of(Derived);
        using component_type = std::remove_reference_t<decltype(component)>;
        if constexpr (requires { typename std::enable_if_t<component_type::holds_input>; })
            return std::addressof(component);
        else if constexpr (qb::detail::derives_from<qb::io::transport::stcp, component_type>) {
            if constexpr (requires { static_cast<qb::io::transport::stcp &>(component); })
                return std::addressof(static_cast<qb::io::transport::stcp &>(component));
            else
                return nullptr;
        } else
            return nullptr;
    }

    /// Whether a dispatch may be asked for what the transport holds: the watcher started and reading, no suspension, a protocol.
    [[nodiscard]] bool
    takes_held_input() const noexcept {
        return this->_async_event.is_active() && (this->_async_event.events & EV_READ) && !reading_paused() && _protocol->ok();
    }
    QB_NOINLINE void         feed_held_input() noexcept;                  ///< A transport's held input is read readiness: defined below.
    QB_MSVC_FORCEINLINE void feed_held_input(std::size_t taken) noexcept; ///< After a read that took `taken` octets: the test before that feed.
};

/**
 * @brief Octets a transport holds for a next `read()` are read readiness of their own: the watcher is fed (Huly QB-86).
 * @details A transport that buffers below its descriptor has nothing left in the socket to raise an event with:
 *          `transport::stcp` keeps, inside the TLS session, the rest of a record its `read()` had no room for, and says
 *          so with `held_input()`. The component is dispatched again for them, as a level-triggered loop dispatches it
 *          for octets still in the socket: with room in the input buffer they are read, and with none the read is
 *          refused (`ErrBufferLimitExceeded`), exactly as for octets on the wire. Two conditions bound it here:
 *          - the watcher is started: a component that called `stop()` is not dispatched. `start()` and
 *            `ready_to_read()` come here once, for a component that resumes or takes over a transport holding octets;
 *          - its protocol is in place: a read dispatch without one ends the component, so a `start()` made before
 *            `switch_protocol<P>()` feeds nothing.
 *          Nothing for a transport that does not say that it holds input (`detail::holds_input`).
 */
template <typename _Derived>
QB_NOINLINE void
input<_Derived>::feed_held_input() noexcept {
    if constexpr (detail::holds_input<decltype(qb_input_holder())>) {
        if (takes_held_input() && qb_input_holder()->held_input() != 0)
            this->_async_event.feed_event(EV_READ);
    }
}

/**
 * @brief After the read of a dispatch: the feed above, entered only for a read that can have left input.
 * @param taken The octets that read took.
 * @details A third condition, tested inline where the read was made (the feed itself is kept out of line): the read
 *          took octets. A fed event runs in the loop pass that fed it, so a transport whose `held_input()` stayed
 *          non-zero while its `read()` took nothing would never let that pass end. A transport that also declares
 *          `last_read_filled()` is asked that first -- for `transport::stcp` a flag its `read()` records: only a read
 *          that filled the place it asked for can leave octets of its record in the session, so an ordinary TLS
 *          dispatch enters no feed and calls nothing of the TLS library for it.
 */
template <typename _Derived>
QB_MSVC_FORCEINLINE void
input<_Derived>::feed_held_input(std::size_t const taken) noexcept {
    if constexpr (detail::holds_input<decltype(qb_input_holder())>) {
        bool may_hold = true; // the transport's word on the read it just made, when it gives one
        if constexpr (requires { qb_input_holder()->last_read_filled(); })
            may_hold = qb_input_holder()->last_read_filled();
        if (may_hold && taken != 0)
            feed_held_input();
    }
}

/// The same for a bidirectional component, whose watcher must also be reading: see `input`'s, above.
template <typename _Derived>
QB_NOINLINE void
io<_Derived>::feed_held_input() noexcept {
    if (!takes_held_input())
        return;
    bool asked = false; // the read a held record's flush left due under a suspension, or octets the transport holds
    if constexpr (detail::tls_io<_Derived>)
        asked = std::exchange(_tls_read_due, false);
    if constexpr (detail::holds_input<decltype(qb_input_holder())>)
        asked = asked || qb_input_holder()->held_input() != 0;
    if (asked)
        this->_async_event.feed_event(EV_READ);
}

/// After the read of a dispatch, as `input`'s: the feed is entered only for a read that can have left input.
template <typename _Derived>
QB_MSVC_FORCEINLINE void
io<_Derived>::feed_held_input(std::size_t const taken) noexcept {
    if constexpr (detail::holds_input<decltype(qb_input_holder())>) {
        bool may_hold = true; // the transport's word on the read it just made, when it gives one
        if constexpr (requires { qb_input_holder()->last_read_filled(); })
            may_hold = qb_input_holder()->last_read_filled();
        if (may_hold && taken != 0)
            feed_held_input();
    }
}

} // namespace qb::io::async

#undef QB_ASKS_THE_CLASS
#undef QB_GIVEN_BY_THE_COMPONENT
#undef QB_IS_THE_COMPONENTS
#undef Derived
#endif // QB_IO_ASYNC_IO_H
