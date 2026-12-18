/**
 * @file qb/io/async/destructible.h
 * @brief The opt-in of a standalone io object that may be destroyed in any of its handlers: `destructible_in_handlers`,
 *        the frames qb's io functions hold around those handlers, and the mark a destruction leaves in them.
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
#include <type_traits>
#include <qb/io/async/teardown.h> /* detail::handler_mark_of, which this header specializes for io<D> */

namespace qb::io::async {

template <typename _Derived>
class io;

namespace detail {
struct handler_frame_access;
} // namespace detail

/**
 * @class destructible_in_handlers
 * @ingroup Async
 * @brief Derive a standalone io object from this base, publicly, and it may be destroyed in any of its handlers.
 * @details An io object that is not derived from it must not be destroyed inside its own handlers but in
 *          `on(event::dispose&&)`, the last one (`io<>::dispose()`): the frame of qb that ran the handler reads the
 *          object after it returns -- the message counter after `on(message)`, the rest of `dispose()` after
 *          `on(event::disconnected&&)` --: a use-after-free, as in 3.3. Derived from it, a standalone object
 *          (`io<>`, `tcp::client<D>`, `tcp::ssl::client<D>`, `udp::client<D>`, `udp::server<D>`) may be destroyed --
 *          `delete`, the `reset()` of the `unique_ptr` that owns it -- in `on(message)` (through qb's stream and datagram
 *          protocols), `on(event::pending_read&&)`, `on(event::eof&&)`, `on(event::pending_write&&)`, `on(event::eos&&)`,
 *          `on(event::disconnected&&)`, `on(event::dispose&&)` and its own `with_timeout` timer's `on(event::timer&)`,
 *          and in what any of them calls. What follows such a destruction: no later handler of that dispatch, no
 *          `on(event::disconnected&&)`, no `on(event::dispose&&)`, no close after the peer; the object's destructor
 *          stops its watcher and closes its descriptor, exactly as a destruction outside every handler does. A handler
 *          that throws after it destroyed its object has its exception logged; nothing of the object is read.
 *
 *          How: every function of qb that runs a handler of the object is under a frame of it -- the io dispatch
 *          (`io<>::on(event::io const&)`), `io<>::dispose()` (reached outside a dispatch through `disconnect_now()`),
 *          the timer's `on(event::timer&)` --: the outermost frame on the stack puts a mark on its own stack and the
 *          object holds one pointer to it, null outside every frame; a frame under it shares that mark, and nothing is
 *          linked. This base's destructor sets the mark. Each place of qb that reads the object after a handler
 *          returns -- or after a function that ran one returns -- reads the mark first: set, it returns at once, and
 *          reads nothing of the object, its protocol or the event it was dispatched. A protocol of one's own ends its
 *          `onMessage()` with the call of the handler, as qb's do, or reads nothing of itself after it: it is destroyed
 *          with the object.
 *
 *          What it costs: a pointer in the object; under a frame a few loads and tests per dispatch and one per message,
 *          for an object derived from this base. Every other type compiles none of it: each test is under
 *          `if constexpr` on this base, a statement it changes is kept as it was in the other branch, it reads no mark,
 *          the three frames of such a type are a constant (`frame_for()`), and no signature changed. The opt-in is per
 *          type: qb's client templates do not derive from it. A server session (`has_server`) is refused at compile time: it is
 *          shared-owned, and its io dispatch holds a reference to it. Not covered: `input<>` (an acceptor), `output<>`,
 *          `buffered_io<>` (QUIC stream sessions), the file and directory watchers -- those must not be destroyed inside
 *          their handlers. A QUIC endpoint has its own answer for the same act: an endpoint destroyed under one of its
 *          frames STOPS the process as control returns to that frame (`quic::endpoint::handler_frame`).
 *
 *          A function of the derived class's own that calls something that may destroy the object --
 *          `disconnect_now()`, whose `dispose()` runs `on(event::disconnected&&)` -- holds a `frame` and reads it:
 * @code
 * class Client
 *     : public qb::io::use<Client>::tcp::client<>
 *     , public qb::io::async::destructible_in_handlers {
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
class destructible_in_handlers {
public:
    /**
     * @brief A frame around code that may destroy its object, and the mark the destruction sets (`destroyed()`).
     * @details The outermost frame of the object on the stack puts its own mark in the object, and takes it back at its
     *          end unless the object was destroyed under it; a frame under it shares that mark. An automatic object of a
     *          function that does not suspend under it: never kept, never held across a coroutine's suspension, never
     *          allocated. qb's io functions hold one around every handler they run; a function of the derived class's
     *          own holds one where it calls something that may destroy the object, and reads `destroyed()` before it
     *          reads the object again.
     */
    class frame {
    public:
        explicit frame(destructible_in_handlers &object) noexcept
            : _mark(object._frame) {
            if (_mark)
                return; // under a frame of the object's: that frame's mark is this one's
            _mark = &_destroyed;
            _set  = &object._frame;
            // The address of a mark on the stack, stored in the object: g++ 12 and later (-Wdangling-pointer, in -Wall)
            // cannot see that the frame takes it back at its end -- or that the object is gone when it does not. A
            // false positive, silenced at this one store, as the QUIC endpoint's own frames do.
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#endif
            object._frame = &_destroyed;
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

        /// The frame's end: the outermost one takes its mark back from the object -- unless the object was destroyed
        /// under it, and is not read.
        ~frame() noexcept {
            if (_set && !_destroyed)
                *_set = nullptr;
        }

        /// Whether the object was destroyed under this frame -- or under the outermost frame of its stack, which this one
        /// shares. Read before the object, never after: set, the object is gone.
        [[nodiscard]] bool
        destroyed() const noexcept {
            return *_mark;
        }

    private:
        bool  *_mark;                ///< the outermost frame's mark: its own when it is the outermost
        bool **_set       = nullptr; ///< the object's pointer, when this frame set it
        bool   _destroyed = false;   ///< set by the object's destructor, through its pointer
    };

protected:
    destructible_in_handlers() noexcept = default;

    destructible_in_handlers(destructible_in_handlers const &)            = delete;
    destructible_in_handlers &operator=(destructible_in_handlers const &) = delete;

    /// Destroyed under a frame: the frame's mark is set -- every frame of that stack returns as control comes back to it,
    /// reading nothing of the object.
    ~destructible_in_handlers() noexcept {
        if (_frame)
            *_frame = true;
    }

private:
    friend struct detail::handler_frame_access;

    bool *_frame = nullptr; ///< the mark of the outermost frame of this object on the stack; null outside every frame
};

namespace detail {

/// Whether `T` opted in: derived from `destructible_in_handlers`, read from its BASES, never from a name looked up in the
/// program's class.
template <typename T>
concept destructible_object = std::derived_from<T, destructible_in_handlers>;

/// How qb's io functions reach the mark of an object that opted in.
struct handler_frame_access {
    /// The mark of the outermost frame of `object` on the stack: read before a handler, it says after the handler
    /// whether the object is still there. Only under a frame.
    [[nodiscard]] static bool const &
    mark(destructible_in_handlers &object) noexcept {
        assert(object._frame && "a handler of an object destructible in its handlers runs under no frame of it");
        return *object._frame;
    }
};

/// What a function of qb that runs under a frame reads, before a handler, of an object that opted in: the mark of
/// that frame, which says after the handler whether the object is still there.
class frame_mark {
    bool const &_mark;

public:
    explicit frame_mark(destructible_in_handlers &object) noexcept
        : _mark(handler_frame_access::mark(object)) {}

    /// The io base of an object that opted in (`detail::run_session_handler()`): its object, then this base.
    template <typename D>
    explicit frame_mark(io<D> &component) noexcept
        : frame_mark(static_cast<D &>(component)) {}

    [[nodiscard]] bool
    destroyed() const noexcept {
        return _mark;
    }
};

/// The frame qb's io functions hold around a handler of `object`: its `destructible_in_handlers::frame` when its type
/// opted in. For any other type a constant, `0`: not an object of a class type, which a compiler ends at every exit of
/// its scope and may lay those exits out differently for -- nothing, and the same instructions as without it.
template <typename T>
[[nodiscard]] auto
frame_for(T &object) noexcept {
    if constexpr (destructible_object<T>)
        return destructible_in_handlers::frame{object};
    else
        return 0;
}

/// What `run_session_handler()` reads of the `io<>` base of an object: the mark of its frame when the object opted in.
template <typename D>
struct handler_mark_of<io<D>> {
    static constexpr bool marked = destructible_object<D>;
    using type                   = frame_mark;
};

} // namespace detail

} // namespace qb::io::async

#endif // QB_IO_ASYNC_DESTRUCTIBLE_H
