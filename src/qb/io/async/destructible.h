/**
 * @file qb/io/async/destructible.h
 * @brief The opt-in of a standalone io object that may be destroyed in any of its handlers:
 *        `destructible_in_handlers<T>`, the one spelling qb honours and the refusal of every other, the frames qb's io
 *        functions hold around those handlers, and the mark a destruction leaves in them.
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
 * @ingroup Async
 */

#ifndef QB_IO_ASYNC_DESTRUCTIBLE_H
#define QB_IO_ASYNC_DESTRUCTIBLE_H

#include <cassert>
#include <concepts>
#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>
#include <qb/io/async/teardown.h>   /* detail::handler_mark_of, which this header specializes for io<D> */
#include <qb/utility/part.h>        /* qb::detail::part_t */
#include <qb/utility/type_traits.h> /* qb::has_on */
#include <qb/uuid.h>                /* the key of a session in its registry */

namespace qb::io::async {

template <typename _Derived, typename _Session>
class io_handler;

template <typename _Derived>
class io;

template <typename T>
class destructible_in_handlers;

namespace detail {

struct handler_frame_access;

/// One frame of an object on the stack: whether the object was destroyed under it, and the frame it was made under -- null
/// in the one record that is no frame's. The mark first: `outer` then lies beside the frame's own member, one store for both.
struct handler_frame_record {
    bool                  destroyed = false;
    handler_frame_record *outer     = nullptr;
};

/// The lifetime of a session registry (`io_handler`) or of an acceptor, as the functions OF THAT REGISTRY OR ACCEPTOR
/// that run the program's code read it: a hook, a session's destructor, the handler of an accepted socket or of the
/// listening socket's end may end the server. Such a function holds a `frame` across that code -- a record on its own
/// stack that the lifetime points at, as an object destructible in its handlers points at its frames
/// (`handler_destructible`) -- and reads `destroyed()` before it reads the registry again: the registry's destructor
/// marked the record of every frame it was under. A frame is made by a function that runs ON a registry that lives:
/// the registry's own (`extractSession()`, the registration hook, `clear_sessions()`, the assignment, a broadcast made
/// under another, a session's end told to a `disconnected()` of the program's) and the acceptor's (its dispatch, its
/// `dispose()`). A SESSION makes none: it cannot know that its server lives, and is told of its end instead
/// (`server_end_access`).
///
/// A registry has one in its state (`session_registry`), an acceptor one as a PRIVATE MEMBER, reached through
/// `registry_lifetime_access`. Neither has it as a base, nor a member function that returns it: the program's server
/// derives from both, and whatever they declared for it would be one more name in the program's class -- as a base it
/// gave every server a `frame` and a `mark_destroyed`, and a server whose program declares one of them no longer
/// compiled where it used it (Huly QB-1284).
class registry_lifetime {
public:
    /// An automatic object of the function that runs the program's code, as `handler_destructible::frame` is: never
    /// kept, never moved, never allocated, so that frames end in the reverse of the order they were made in -- which a
    /// build that keeps assertions checks at each end.
    class frame {
    public:
        explicit frame(registry_lifetime *owner) noexcept
            : _owner(owner) {
            _record.outer = _owner->_frame;
            // The address of a record on the stack, stored in the registry or the acceptor: the false positive of g++ 12
            // and later that handler_destructible::frame names below, silenced at this one store as there.
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#endif
            _owner->_frame = &_record;
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic pop
#endif
        }
        frame(frame const &)                     = delete;
        frame(frame &&)                          = delete;
        frame       &operator=(frame const &)    = delete;
        frame       &operator=(frame &&)         = delete;
        static void *operator new(std::size_t)   = delete; // one call's scope: never kept
        static void *operator new[](std::size_t) = delete;
        ~frame() noexcept {
            if (!_record.destroyed) {
                // A frame still above this one would lose the mark of a later destruction and restore a dead record.
                assert(_owner->_frame == &_record && "a frame of a registry or an acceptor outlived the frame it was made under");
                _owner->_frame = _record.outer;
            }
        }
        [[nodiscard]] bool
        destroyed() const noexcept {
            return _record.destroyed;
        }

    private:
        registry_lifetime   *_owner;
        handler_frame_record _record{};
    };

    registry_lifetime() noexcept                            = default;
    registry_lifetime(registry_lifetime const &)            = delete;
    registry_lifetime &operator=(registry_lifetime const &) = delete;

    /// Its holder ends: the record of every frame the holder is under is marked. Those frames belong to functions
    /// further up the stack, which read their record only once control is back to them -- after the whole of the
    /// holder's destructor --, so that where in it this member dies changes nothing they read. A frame made meanwhile,
    /// by a session's destructor that reaches the registry while it lets its sessions go, is made and ended inside
    /// the holder's destructor: it is not on the chain any more, and it read a registry that was still there.
    ~registry_lifetime() noexcept {
        for (auto *record = _frame; record->outer != nullptr; record = record->outer)
            record->destroyed = true;
    }

private:
    handler_frame_record                 *_frame = const_cast<handler_frame_record *>(&_no_frame);
    static constexpr handler_frame_record _no_frame{};
};

/// How qb reaches the lifetime an acceptor holds: it befriends this struct, and nothing of it is a name in the program's
/// classes.
struct registry_lifetime_access {
    template <typename D, typename P>
    [[nodiscard]] static registry_lifetime &
    of_acceptor(tcp::acceptor<D, P> &acceptor) noexcept {
        return acceptor.__lifetime__;
    }
};

/// Whether a class is qb's TCP acceptor itself: the class its `input<>` base and its accept protocol are named.
template <typename T>
inline constexpr bool is_acceptor = false;
template <typename D, typename P>
inline constexpr bool is_acceptor<tcp::acceptor<D, P>> = true;

/// The frame qb holds around a handler an acceptor runs -- the program's on(socket), and through qb's server the
/// registration and its on(Session&) hook, and its `on(event::disconnected&&)`, the end of its listening socket --,
/// each of which may release the server. For any other type a constant, `0`, as `frame_for()` gives: nothing, and
/// the same instructions as without it.
template <typename T>
[[nodiscard]] auto
acceptor_frame_for(T &object) noexcept {
    if constexpr (is_acceptor<T>)
        return registry_lifetime::frame{&registry_lifetime_access::of_acceptor(object)};
    else
        return 0;
}

/// What the byte each of qb's io bases keeps for its end holds (`_is_disposed`): nothing for an object that lives, one
/// for an object `dispose()` ended, and this for a session whose SERVER ended while somebody else still owned it -- the
/// dispatch it is under, a broadcast, the program. Such a session is over, for good: `start()` and `reset_io_state()`
/// leave the value in place.
inline constexpr unsigned char ended_with_its_server = 2;

/// What `start()` and `reset_io_state()` make of that byte: nothing is left of an end -- but of its server's, for a
/// session (`HasServer`), which no start undoes.
template <bool HasServer>
[[nodiscard]] constexpr unsigned char
started_again(unsigned char ended) noexcept {
    return HasServer ? static_cast<unsigned char>(ended & ended_with_its_server) : static_cast<unsigned char>(0);
}

/// How a registry that ends tells a session its table held and somebody else still owns (`session_registry::end_()`): the
/// session ends WITH its server. `input<>`, `output<>` and `io<>` befriend this struct; nothing of it is a name in the
/// program's classes.
///
/// What a session so told is, in ONE place:
///  - its byte says so (`ended_with_its_server`): a `dispose()` under way reads it as its handler returns and tells no
///    server, one still to come returns at once -- `on(event::disconnected&&)` is NOT called, as for the sessions that
///    die with their server, and nothing of the server is read;
///  - it has a reason (the one it had, else `user_initiated`): the read pass it is under ends with the message being
///    handled, and no other handler of the session is called;
///  - its watcher is stopped, and from here on serves nothing: whatever starts or feeds it again -- `disconnect()`,
///    `start()` on another transport -- reaches a function that stops it, never the session's dispatch, which asks the
///    server for the session's owner;
///  - a lingering close is over, and its transport is closed as the session's destructor closes it: outright, a TLS
///    stream with output still queued without its `close_notify`. Its buffers stay as they are -- the handler that
///    ended the server may still be reading the message it was given.
/// Its inactivity timer is the registry's to stop (`io_handler`), which knows how a session names it.
struct server_end_access {
    /// What the watcher of a session whose server ended calls: it stops.
    template <typename Watcher>
    static void
    serves_nothing(Watcher &watcher, int) {
        watcher.stop();
    }

    template <template <typename> class Base, typename D>
    requires requires(Base<D> &io) {
        io._is_disposed = ended_with_its_server;
        io._reason      = 0;
    }
    QB_NOINLINE QB_COLD static void
    tell(Base<D> &io) noexcept {
        io._is_disposed = ended_with_its_server;
        if (io._reason == 0)
            io._reason = static_cast<int>(event::disconnect_reason::user_initiated);
        io._async_event.stop();
        io._async_event.template set<&server_end_access::serves_nothing<typename std::remove_reference_t<decltype(io._async_event)>::ev_t>>();
        if constexpr (requires { io.end_linger(); })
            io.end_linger();
        auto &component = component_of(static_cast<D &>(io));
        bool  complete  = true;
        if constexpr (requires { component.pendingWrite(); })
            complete = component.pendingWrite() == 0;
        end_transport(component.transport(), true, complete, qb::duration::zero());
    }

    /// Whether a session was told already: it is told once.
    template <template <typename> class Base, typename D>
    [[nodiscard]] static bool
    told(Base<D> const &io) noexcept {
        return io._is_disposed == ended_with_its_server;
    }
};

/**
 * @brief What `destructible_in_handlers<T>` holds and does, whatever `T`: the object's pointer to the record of its
 *        innermost frame, the frames, and the destructor that marks them. Never a base one writes:
 *        `destructible_in_handlers<T>` is.
 * @details qb's io functions read the opt-in from this class -- `destructible_object<D>` -- and make their frames of
 *          it, so that a class further derived from the one that opted in (one that adds a `with_timeout` of its own)
 *          is seen too.
 */
class handler_destructible {
public:
    /**
     * @brief A frame around code that may destroy its object, and the mark the destruction sets (`destroyed()`).
     * @details A frame holds a record on its own stack: it puts its address in the object, with the address the object
     *          held -- the record of the frame it is under, or the one record that is no frame's --, and puts that one
     *          back at its end unless the object was destroyed under it. An automatic object of a function that does
     *          not suspend under it: never kept, never held across a coroutine's suspension, never allocated. qb's io
     *          functions hold one around every handler they run; a function of the derived class's own holds one where
     *          it calls something that may destroy the object, and reads `destroyed()` before it reads the object again.
     */
    class frame {
    public:
        explicit frame(handler_destructible &object) noexcept
            : _record{false, object._frame}
            , _object(object) {
            // The address of a record on the stack, stored in the object: g++ 12 and later (-Wdangling-pointer, in -Wall)
            // cannot see that the frame takes it back at its end -- or that the object is gone when it does not. A
            // false positive, silenced at this one store, as the QUIC endpoint's own frames do.
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#endif
            object._frame = &_record;
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic pop
#endif
        }
        frame(frame const &)                     = delete;
        frame(frame &&)                          = delete;
        frame       &operator=(frame const &)    = delete;
        frame       &operator=(frame &&)         = delete;
        static void *operator new(std::size_t)   = delete; // one call's scope: never kept
        static void *operator new[](std::size_t) = delete;

        /// The frame's end: the object holds again what it held before this frame -- unless it was destroyed under it,
        /// and is not read.
        ~frame() noexcept {
            if (!_record.destroyed) {
                // A frame still above this one would lose the mark of a later destruction and restore a dead record.
                assert(_object._frame == &_record && "a frame or protocol_pass() outlived its enclosing frame");
                _object._frame = _record.outer;
            }
        }

        /// Whether the object was destroyed under this frame. Read before the object, never after: set, the object is
        /// gone.
        [[nodiscard]] bool
        destroyed() const noexcept {
            return _record.destroyed;
        }

    private:
        handler_frame_record  _record; ///< `destroyed` is set by the object's destructor, through the object's pointer
        handler_destructible &_object; ///< read at the frame's end alone, to give the object back what it held
    };

    handler_destructible(handler_destructible const &)            = delete;
    handler_destructible &operator=(handler_destructible const &) = delete;

protected:
    /// Destroyed under its frames: each one's record is marked -- every frame of that stack returns as control comes back
    /// to it, reading nothing of the object. Under none, the walk ends where it starts and nothing is written.
    ~handler_destructible() noexcept {
        for (handler_frame_record *record = _frame; record->outer != nullptr; record = record->outer)
            record->destroyed = true;
    }

private:
    friend struct handler_frame_access;
    template <typename T>
    friend class qb::io::async::destructible_in_handlers;

    /// Only `destructible_in_handlers<T>` makes it: a class that derives from this one directly -- a name of `detail`,
    /// whose refusals it would skip -- has no constructor.
    handler_destructible() noexcept = default;

    /// The record that is no frame's: what an object under no frame points at, and where every walk ends. Constant, so
    /// that nothing can mark it: it is told from a frame's record by its null `outer`, never by its address.
    static constexpr handler_frame_record _no_frame{};

    /// The record of the innermost frame of this object on the stack; `_no_frame` under none. Never null: only a frame
    /// writes it, with its own record or with what it found.
    handler_frame_record *_frame = const_cast<handler_frame_record *>(&_no_frame);
};

/// Whether qb's io functions hold frames around the handlers of a `T`: its class, or one of its bases, opted in
/// (`destructible_in_handlers`). Read from its BASES, never from a name looked up in the program's class.
template <typename T>
concept destructible_object = std::derived_from<T, handler_destructible>;

/// Whether `T` declares a handler of one of `Events`. qb tests a frame's mark after a function that runs such a handler
/// only where the class declares one: a function that ran none left the object as it was.
template <typename T, typename... Events>
concept declares_one_of = (qb::has_on<T, Events> || ...);

/// Declared only: names, from a pointer to a class, the `X` of its one public base `io<X>` -- the class named to qb's
/// io template, whose handlers qb calls.
template <typename X>
std::type_identity<X> io_named_by(io<X> const *);

/// `type`: the class named to qb's io template among the public bases of `T`; `void` for a class with no such base, or
/// with two.
template <typename T, typename = void>
struct class_named_to_io {
    using type = void;
};
template <typename T>
struct class_named_to_io<T, std::void_t<decltype(detail::io_named_by(std::declval<T *>()))>> {
    using type = typename decltype(detail::io_named_by(std::declval<T *>()))::type;
};

/// What qb makes of `class T : ..., destructible_in_handlers<T>`, read where `T` is complete: honoured, or the one
/// reason it is not -- the first that holds, so that a refused class gets one message.
enum class opt_in : unsigned char {
    honoured,
    not_a_public_base,   ///< `destructible_in_handlers<T>` is a private, protected or ambiguous base of `T`
    not_an_io_object,    ///< `T` has no public base `io<X>`: an `input<>`, an `output<>`, a watcher, a mixin
    not_the_class_named, ///< `T` derives from the class named to qb's io template: qb calls that class's handlers
    a_server_session,    ///< `T` is a server's session
};

template <typename T>
[[nodiscard]] constexpr opt_in
opt_in_of() noexcept {
    if constexpr (!std::derived_from<T, destructible_in_handlers<T>>)
        return opt_in::not_a_public_base;
    else if constexpr (std::is_void_v<typename class_named_to_io<T>::type>)
        return opt_in::not_an_io_object;
    else if constexpr (!std::is_same_v<typename class_named_to_io<T>::type, T>)
        return opt_in::not_the_class_named;
    else if constexpr (component_t<T>::has_server)
        return opt_in::a_server_session;
    else
        return opt_in::honoured;
}

} // namespace detail

/**
 * @class destructible_in_handlers
 * @ingroup Async
 * @brief Derive a standalone io object from this base, publicly, naming its own class -- as
 *        `std::enable_shared_from_this<T>` is named --, and it may be destroyed in any of its handlers.
 * @tparam T The class that derives from it: the class named to qb's io template.
 * @details An io object that is not derived from it must not be destroyed inside its own handlers but in
 *          `on(event::dispose&&)`, the last one (`io<>::dispose()`): the frame of qb that ran the handler reads the
 *          object after it returns -- the message counter after `on(message)`, the rest of `dispose()` after
 *          `on(event::disconnected&&)` --: a use-after-free, as in 3.3. Derived from it, a standalone object
 *          (`io<T>`, `tcp::client<T, Transport>`, `tcp::ssl::client<T>`, `udp::client<T>`, `udp::server<T>`) may be
 *          destroyed -- `delete`, the `reset()` of the `unique_ptr` that owns it -- in `on(message)` (through qb's
 *          stream and datagram protocols), `on(event::pending_read&&)`, `on(event::eof&&)`,
 *          `on(event::pending_write&&)`, `on(event::eos&&)`, `on(event::disconnected&&)`, `on(event::dispose&&)` and
 *          its own `with_timeout` timer's `on(event::timer&)`, and in what any of them calls. What follows such a
 *          destruction: no later handler of that dispatch, no `on(event::disconnected&&)`, no `on(event::dispose&&)`,
 *          no close after the peer; the object's destructor stops its watcher and closes its descriptor, exactly as a
 *          destruction outside every handler does. A handler that throws after it destroyed its object has its
 *          exception logged as that -- "its object was destroyed by it" --, the teardown hooks as every other; nothing
 *          of the object is read. The same holds for the code of the program that qb runs for the object outside its
 *          handlers: the destructor of a protocol it ends -- those a dispatch retired, ended once it returns, those a
 *          `clear_protocols()` or a `reset_for_reconnect()` ends at once, those the end of a `protocol_pass()` ends --,
 *          and what the call a `protocol_pass()` is held across runs. A protocol's constructor, `getMessageSize()`,
 *          `reset()` and `not_ok()` destroy nothing: qb reads the object after them -- the first runs in its
 *          `switch_protocol()`, also from the constructor of qb's client templates, where the object is not yet made.
 *
 *          A TLS context's callbacks (`on_verify`, `on_keylog`, `on_sni`) run inside the TLS library. They must keep
 *          the object alive until the library returns, even when it opted in.
 *
 *          Write `class T : public <qb's io base, naming T>, public destructible_in_handlers<T>`. A class derived from
 *          `T` inherits that opt-in. The base may also be virtual for `T` itself. Only `T` can construct it, so a
 *          further derived class cannot initialize that virtual base. Use the non-virtual form for further derivation.
 *          The refusals, each a `static_assert` of this base's destructor, read where `T` is complete:
 *          - the base is private, protected or ambiguous (`class T : ..., destructible_in_handlers<T>` is private);
 *          - `T` is no io object this covers: an `input<>` (an acceptor), an `output<>`, a `buffered_io<>` (a QUIC
 *            stream session), a file or directory watcher, a mixin -- those must not be destroyed inside their handlers.
 *            qb's TCP acceptor needs no opt-in for what it is covered for: a server may be released in the handler of
 *            an accepted socket, in its registration hook, in its own `on(event::disconnected&&)` -- the end of its
 *            listening socket -- and in any handler, hook or destructor of its sessions (`detail::registry_lifetime`);
 *          - `T` is derived from the class named to qb's io template (`class Leaf : public Client,
 *            public destructible_in_handlers<Leaf>`): qb calls `Client`'s handlers, and `Client` is the class to derive;
 *          - `T` is a server's session (`has_server`): it is shared-owned, and its io dispatch holds a reference to it.
 *          A class that names another (`class A : ..., public destructible_in_handlers<B>`) does not compile either:
 *          only `T` constructs `destructible_in_handlers<T>` -- the compiler's own access error, at the constructor of
 *          `A`. For the same reason the base is a direct base of `T`: a class template of the program's that derives
 *          from it for its parameter is refused too. So is a class that derives from `detail::handler_destructible`, the
 *          base of this one, directly: only `destructible_in_handlers<T>` constructs it. When `T` is an aggregate,
 *          `T t{};` outside the class would require the caller to construct the base. For such a `T`,
 *          write `T t;`, `new T()`, `std::make_unique<T>()`, or declare a constructor.
 *
 *          How: every function of qb that runs a handler of the object, or code of the program for it, is under a
 *          frame of it -- the io dispatch (`io<>::on(event::io const&)`), `io<>::dispose()` (reached outside a dispatch
 *          through `disconnect_now()`), the timer's `on(event::timer&)`, `clear_protocols()`, `reset_for_reconnect()`,
 *          and the pass `protocol_pass()` returns, a frame too --: a frame keeps a record on its own stack, the object
 *          points at the record of its innermost frame, and each record at the one its frame was made under. Under no
 *          frame the object points at one constant record that is no frame's: its pointer is never null, in any build.
 *          This base's destructor marks the record of every frame the object is under. Each place of qb that reads the
 *          object after a handler returns -- after a function that ran one, after a protocol's destructor -- reads its
 *          frame's record first: marked, it returns at once, and reads nothing of the object, its protocols, its
 *          protocol list or the event it was dispatched. A protocol of one's own ends its `onMessage()` with the call of
 *          the handler, as qb's do, or reads nothing of itself after it: it is destroyed with the object.
 *
 *          What it costs an object derived from this base: a pointer in the object. A dispatch makes one frame and ends
 *          it -- a record of two words on the stack, the object's pointer read and written at one end, the record's mark
 *          read and the pointer written back at the other. A message costs one test: the address of the record read
 *          before the handler, for the object cannot be asked after it, and the record's mark read after it. A
 *          notification handler (`on(event::eof&&)`, `on(event::pending_read&&)`, `on(event::eos&&)`,
 *          `on(event::pending_write&&)`) costs one test of the mark after the function that ran it, compiled only for a
 *          class that declares it, and the record's address read before it for the `catch` when it may throw. The end
 *          of protocols, a clear, a pass and a reconnect's reset cost a frame and a test after each destructor, off the
 *          path of a dispatch that ends none. Every other type compiles none of it: each test is under `if constexpr` on
 *          this base, a statement it changes is kept as it was in the other branch, it reads no mark, the three frames
 *          of such a type are a constant (`frame_for()`), and no signature changed. The opt-in is per type: qb's client
 *          templates do not derive from it. A QUIC endpoint has its own answer for the same act: an endpoint destroyed
 *          under one of its frames STOPS the process as control returns to that frame (`quic::endpoint::handler_frame`).
 *
 *          A function of the derived class's own that calls something that may destroy the object --
 *          `disconnect_now()`, whose `dispose()` runs `on(event::disconnected&&)` -- holds a `frame` and reads it:
 * @code
 * #include <qb/io/async.h>
 * class Client : public qb::io::use<Client>::tcp::client<>
 *     , public qb::io::async::destructible_in_handlers<Client> {
 * public:
 *     std::unique_ptr<Client> *owner = nullptr; // what owns it: its handlers may reset it
 *
 *     void on(qb::io::async::event::disconnected &&) { owner->reset(); } // destroyed in its own handler
 *
 *     // A function of its own: disconnect_now() runs on(event::disconnected&&) before it returns.
 *     bool close() {
 *         const frame scope{*this};
 *         this->disconnect_now();
 *         return !scope.destroyed(); // destroyed: nothing of it is read
 *     }
 * };
 * @endcode
 */
template <typename T>
class destructible_in_handlers : public detail::handler_destructible {
    friend T;

    /// Only `T` makes it: a class that names another's does not compile.
    destructible_in_handlers() noexcept = default;

protected:
    /// Where `T` is complete: the one spelling qb honours, or the reason this one is refused.
    ~destructible_in_handlers() noexcept {
        static_assert(detail::opt_in_of<T>() != detail::opt_in::not_a_public_base,
                      "destructible_in_handlers<T> is not a public base of T, and qb would not see the opt-in: write "
                      "class T : public <the io base of qb that names T>, public qb::io::async::destructible_in_handlers<T>");
        static_assert(detail::opt_in_of<T>() != detail::opt_in::not_an_io_object,
                      "destructible_in_handlers<T>: T is not an io object the opt-in covers -- it covers the class named "
                      "to io<T>, tcp::client<T, Transport>, tcp::ssl::client<T>, udp::client<T> or udp::server<T>, not an "
                      "input<>, an output<>, a buffered_io<>, a watcher or a mixin, which must not be destroyed inside "
                      "their own handlers: remove the base");
        static_assert(detail::opt_in_of<T>() != detail::opt_in::not_the_class_named,
                      "destructible_in_handlers<T>: T is not the class named to the io template of qb, whose handlers qb "
                      "calls: remove this base from T and use the named class's non-virtual opt-in, adding it there if absent");
        static_assert(detail::opt_in_of<T>() != detail::opt_in::a_server_session,
                      "destructible_in_handlers<T>: T is a session of a server, which is shared-owned and whose io "
                      "dispatch holds a reference to it -- only a standalone io object opts in: remove the base");
    }
};

namespace detail {

/// How qb's io functions reach the frames of an object that opted in.
struct handler_frame_access {
    /// The record of the innermost frame of `object` on the stack: read before a handler, it says after the handler
    /// whether the object is still there. Under no frame it is the record that is no frame's, which nothing marks.
    [[nodiscard]] static handler_frame_record const *
    record(handler_destructible const &object) noexcept {
        return object._frame;
    }

    /// Whether a frame of `object` is on the stack: true inside every handler qb runs, false once the function that
    /// ran it has returned.
    [[nodiscard]] static bool
    framed(handler_destructible const &object) noexcept {
        return object._frame->outer != nullptr;
    }
};

/// What a function of qb that runs under a frame reads, before a handler, of an object that opted in: the record of
/// that frame, which says after the handler whether the object is still there.
class frame_mark {
    handler_frame_record const *_record;

public:
    explicit frame_mark(handler_destructible const &object) noexcept
        : _record(handler_frame_access::record(object)) {
        assert(_record->outer != nullptr && "a handler of an object destructible in its handlers runs under no frame of it");
    }

    /// The io base of an object that opted in (`detail::run_session_handler()`): its object, then this base.
    template <typename D>
    explicit frame_mark(io<D> &component) noexcept
        : frame_mark(static_cast<handler_destructible const &>(static_cast<D &>(component))) {}

    [[nodiscard]] bool
    destroyed() const noexcept {
        return _record->destroyed;
    }
};

/// The frame qb's io functions hold around a handler of `object`: its `handler_destructible::frame` when its type
/// opted in. For any other type a constant, `0`: not an object of a class type, which a compiler ends at every exit of
/// its scope and may lay those exits out differently for -- nothing, and the same instructions as without it.
template <typename T>
[[nodiscard]] auto
frame_for(T &object) noexcept {
    if constexpr (destructible_object<T>)
        return handler_destructible::frame{object};
    else
        return 0;
}

/// What `run_session_handler()` reads of the `io<>` base of an object: the mark of its frame when the object opted in.
template <typename D>
struct handler_mark_of<io<D>> {
    static constexpr bool marked = destructible_object<D>;
    using type                   = frame_mark;
};

struct registry_link_access;

/// The place of a session in the list of the registry that registered it (`io_handler::registerSession()`), a member
/// of its `tcp::client<>` part: the session that follows it, and where it is named -- the registry's head, or the
/// `next` of the session before it. Written by the registration, and by the registry's end for a session the program
/// put in its table and somebody else holds; the session leaves the list as it dies, here, and the registry's end
/// takes every session still on it off, telling it (`detail::server_end_access`). A copy of a session is on no list,
/// and has no key: it is a session of its own.
template <typename Part>
class registry_link {
public:
    registry_link() noexcept {}
    registry_link(registry_link const &) noexcept {}
    registry_link &
    operator=(registry_link const &) noexcept {
        return *this;
    }
    ~registry_link() noexcept;

private:
    friend struct registry_link_access;
    friend struct registry_key;
    Part  *_next;            ///< read only while it is on a list
    Part **_named = nullptr; ///< where it is named; null: on no list
    union {
        uuid _key; ///< read as `_next`, and written, only for a class that names its id() (`registry_key`)
    };
};

/// How qb reaches a session's place (`registry_link`): `tcp::client<>` befriends this struct, and nothing of it is a
/// name in the program's classes.
struct registry_link_access {
    template <typename Part>
    [[nodiscard]] static auto
    of(Part &part) noexcept -> decltype((part.__registry_link__)) {
        return part.__registry_link__;
    }

    /// Whether the session is on a list.
    template <typename Part>
    [[nodiscard]] static bool
    listed(Part &part) noexcept {
        return of(part)._named != nullptr;
    }

    /// The session, which `part` is a base of, put first on the list that `head` starts.
    template <typename Part>
    static void
    link(Part &part, Part *&head) noexcept {
        auto &place  = of(part);
        place._next  = head;
        place._named = &head;
        if (head)
            of(*head)._named = &place._next;
        head = std::addressof(part);
    }

    /// The first session of the list `head` starts, taken off it -- on no list from here --, or null.
    template <typename Part>
    [[nodiscard]] static Part *
    take_first(Part *&head) noexcept {
        Part *const first = head;
        if (first) {
            auto &place = of(*first);
            head        = place._next;
            if (head)
                of(*head)._named = &head;
            place._named = nullptr;
        }
        return first;
    }

    template <typename Part>
    static void
    leave(registry_link<Part> &place) noexcept {
        if (place._named) {
            *place._named = place._next;
            if (place._next)
                of(*place._next)._named = place._named;
        }
    }
};

/// The key of a session whose class names its id() itself (Huly QB-1284), for the code of qb's that has the session: its
/// registration, its dispatch and its end. As in 3.3.0 the session is registered under that id(). Its place in the registry
/// (`registry_link`) keeps the key, beside the id of its `tcp::client<>` part, which is the one drawn as the session was
/// made, always: a session whose id() gives another since is still found, without a search. The class of a session that
/// names none is asked nothing, and no key of it is written. `tcp::client<>` and `io_handler` befriend this struct.
struct registry_key {
    /// The place of a session takes its key, before the session is put on the registry's list. The standalone client, which
    /// knows no server, has none: a session on it is found by its id().
    template <typename Part>
    static void
    keep(Part &part, uuid const &key) noexcept {
        if constexpr (requires { registry_link_access::of(part); })
            std::construct_at(std::addressof(registry_link_access::of(part)._key), key);
    }

    /// The key a session was registered under, read of its place while it is on a list. One that is on none -- the program
    /// made it and put it in the table -- has the id of its part. Asked of a part that has a place.
    template <typename Part>
    [[nodiscard]] static uuid const &
    kept(Part const &part) noexcept {
        if (registry_link_access::listed(part)) [[likely]]
            return registry_link_access::of(part)._key;
        return part.id();
    }

    /// The owner a dispatch of the session holds: its server's `session(id)`, asked for the session's id(), then for the
    /// key it was registered under -- and by the address, as another session may have the id since. `Owner`, what that
    /// `session(id)` returns, is found by the caller: this body is compiled where every function of the class has its type.
    template <typename Owner, typename Server, typename Session, typename Part>
    [[nodiscard]] QB_GNU_ALWAYS_INLINE static Owner
    owner(Server &server, Session &session, Part &part) {
        if constexpr (requires { requires qb::detail::part_t<Server, io_handler>::template __names_its_id__<Session>(); }) {
            const auto holds = [&session](Owner const &held) {
                return static_cast<std::shared_ptr<Session> const &>(held).get() == std::addressof(session);
            };
            if (Owner held = server.session(static_cast<uuid>(session.id())); holds(held)) [[likely]]
                return held;
            if (Owner held = server.session(kept(part)); holds(held))
                return held;
            return Owner{};
        } else
            return server.session(part.id());
    }

    /// The key its server is told the session's end by (`io_handler::disconnected()`). A server on several registries has
    /// none: the name is ambiguous there. It is asked only of a server on one: MSVC, asked an ambiguous name in a
    /// requires-expression, first compiles the function of one of the bases for its deduced return type, and stops at
    /// the session of the other (C2664, C3169).
    template <typename Server, typename Session>
    requires(!std::is_void_v<qb::detail::found_part<Server, io_handler>>)
            && requires(Server &server, Session &session) { server.__key_at_its_end__(session); }
    [[nodiscard]] QB_GNU_ALWAYS_INLINE static decltype(auto)
    at_its_end(Server &server, Session &session) {
        return server.__key_at_its_end__(session);
    }

    /// The end of a session told to its server: `tell(server, key)`, written in the io base the session ends on, calls the
    /// server's `disconnected()` with that base's access. The registry's own, and one that is `noexcept`, is called as it
    /// is. One of the program's runs the program's code, then the registry's, which takes the session out: what it throws
    /// is contained by the registry, which takes the session out itself (`session_registry::tell_the_program_()`, Huly
    /// QB-1352). Of a server with no registry of qb's for this session the exception is contained, and that is all.
    template <typename Server, typename Session, typename Key, typename Tell>
    QB_GNU_ALWAYS_INLINE static void
    tell_its_end(Server &server, Session &session, Key &&key, Tell const &tell) {
        if constexpr (noexcept(tell(server, std::forward<Key>(key))) || registrys_own<Server>)
            tell(server, std::forward<Key>(key));
        else if constexpr (requires { requires holds<decltype(handler_of<Session>(server)), Session>; }) {
            auto      &handler    = handler_of<Session>(server);
            const uuid registered = [&]() -> uuid {
                if constexpr (requires { at_its_end(server, session); })
                    return key;
                else
                    return handler.__key_at_its_end__(session); // a server on several registries is told the session's id()
            }();
            handler.__registry__.tell_the_program_(registered, qb::detail::part<tcp::client>(session),
                                                   [&] { tell(server, std::forward<Key>(key)); });
        } else
            run_teardown_hook("a server's disconnected()", [&] { tell(server, std::forward<Key>(key)); });
    }

private:
    /// Whether the `disconnected()` of a server's class is its registry's own: no code of the program's runs in it.
    template <typename Server>
    static constexpr bool registrys_own = requires {
        requires std::is_same_v<decltype(&Server::disconnected), decltype(&qb::detail::found_part<Server, io_handler>::disconnected)>;
    };

    /// The registry a server's class is built on; of one built on several, the one named to `Session`.
    template <typename Session, typename Server>
    requires requires { requires !std::is_void_v<qb::detail::found_part<Server, io_handler>>; }
    [[nodiscard]] static auto &
    handler_of(Server &server) noexcept {
        return qb::detail::part<io_handler>(server);
    }
    template <typename Session, typename Derived>
    [[nodiscard]] static io_handler<Derived, Session> &
    handler_of(io_handler<Derived, Session> &handler) noexcept {
        return handler;
    }

    /// Whether the sessions of a registry are built on the part `Session` is built on.
    template <typename Handler, typename Session>
    static constexpr bool holds = std::is_same_v<typename std::remove_reference_t<decltype((std::declval<Handler>().__registry__))>::linked_t,
                                                 qb::detail::part_t<Session, tcp::client>>;
};

template <typename Part>
registry_link<Part>::~registry_link() noexcept {
    registry_link_access::leave(*this);
}

} // namespace detail

} // namespace qb::io::async

#endif // QB_IO_ASYNC_DESTRUCTIBLE_H
