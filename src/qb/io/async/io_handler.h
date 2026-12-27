/**
 * @file qb/io/async/io_handler.h
 * @brief Session management for the asynchronous IO framework
 *
 * This file defines the io_handler class which provides session management functionality for asynchronous IO
 * operations. It handles the registration, tracking, and cleanup of IO sessions.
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

#ifndef QB_IO_ASYNC_IO_HANDLER_H
#define QB_IO_ASYNC_IO_HANDLER_H

#include <memory>
#include <type_traits>
#include <vector>
#include <qb/system/container/unordered_map.h>
#include <qb/utility/part.h>        // qb::detail::part and detail::session_io_base_t
#include <qb/utility/type_traits.h> // qb::has_on — the two dispatch if-constexpr below test it
#include <qb/uuid.h>
#include <qb/utility/branch_hints.h>
#include <qb/io/async/event/extracted.h>
#include <qb/io/async/teardown.h>
#include <qb/io/async/destructible.h>
#include <qb/io/config.h>

namespace qb::io::async {

template <typename _Derived>
class with_timeout; // io.h: the inactivity timer a session may have (`use<T>::timeout`)
template <typename _Derived, typename _Session>
class io_handler;

namespace inactivity_name_ {
/// The `with_timeout` a named type is, or has as its one base, found by deduction: the timer the extraction stops,
/// through that base -- never a `setTimeout()` the named type declares of its own, which may reach another timer, or
/// none.
template <typename _Derived>
with_timeout<_Derived> &
as_timer(with_timeout<_Derived> &timer) noexcept {
    return timer;
}
/// The name a session declares is usable: it names a public base of the session -- an accessible, unambiguous one,
/// which a pointer to the session converts to (an alias of a reference to it too): never a type the session only
/// converts to, whose timer was stopped in place of the inactivity timer, nor the session itself
/// -- that is a `with_timeout`, or has exactly one as a base.
template <typename _Session>
concept usable =
    requires { typename _Session::inactivity_timer_t; }
    && (!std::is_same_v<std::remove_cvref_t<typename _Session::inactivity_timer_t>, _Session>)
    && std::is_convertible_v<_Session *, std::add_pointer_t<typename _Session::inactivity_timer_t>> && requires(_Session &timed) {
           inactivity_name_::as_timer(static_cast<typename _Session::inactivity_timer_t &>(timed)).setTimeout(qb::duration::zero());
       };
/// The concept read through a class template: every compiler checks the name's access from here, never from the
/// `io_handler` a session may befriend -- g++ and clang accepted a private name there, MSVC
/// refused it.
template <typename _Session>
struct usable_t : std::bool_constant<usable<_Session>> {};
/// qb's mark (Huly QB-1248): a PUBLIC member type `inactivity_timer_t` that names a `with_timeout` -- one, or a class
/// that has exactly one as a base, a reference to one too. Any other member of that name -- a type of the program's
/// own, a data member, a name it keeps private -- is the program's, as in 3.3.0, and is left alone.
template <typename _Session>
concept names_a_timer = requires {
    typename _Session::inactivity_timer_t;
} && requires(std::remove_reference_t<typename _Session::inactivity_timer_t> &named) { inactivity_name_::as_timer(named); };
template <typename _Session>
struct names_a_timer_t : std::bool_constant<names_a_timer<_Session>> {};
} // namespace inactivity_name_

namespace detail {

/// `let_sessions_go()` for a table whose array a `clear()` walks -- the registry ends under a `sessions().clear()`, by
/// the destructor of a session that walk let go --: the array is the walk's, and the sessions leave through the table.
/// It is taken out for two sessions or more; each owner leaves its entry, the entry is erased with nothing in it, and
/// the owner is dropped last -- the one session of a table the same way, in place.
template <typename Table, typename Leaving>
QB_NOINLINE QB_COLD void
let_sessions_go_under_a_walk(Table &sessions, Leaving const &leaving) noexcept {
    if (sessions.size() > 1) {
        Table rest;
        sessions.swap(rest);
        for (std::size_t slot = 0, slots = rest.bucket_count(); slot != slots; ++slot) {
            for (auto at = ska::detailv10::slot_access::head(rest, slot); at != rest.end();
                 at      = ska::detailv10::slot_access::head(rest, slot)) {
                const auto owner(std::move(at->second));
                rest.erase(at); // nothing of the program's runs in it: its value holds no owner
                leaving(owner);
            }
        }
    } else {
        const auto only = sessions.begin();
        const auto owner(std::move(only->second));
        sessions.erase(only);
        leaving(owner);
    }
}

/// The sessions of a registry that ends, let go outside its table (`session_registry::end_()`), one at a time and in the
/// order the table's own `clear()` destroys them (its slots ascending, each slot's chain from its head): the table's
/// array is taken out, whole, and the table left with no session; each owner leaves its entry, the entry is freed with
/// nothing in it, and the owner is dropped last. Each owner is shown to `leaving` just before it is dropped: the
/// registry asks there whether somebody else still holds that session -- the dispatch it is under, a broadcast, the
/// program --, as the owner's count says then, never before: a destructor run here that takes an owner of a session
/// still to come is seen when that session's turn comes.
/// The array is walked where it is and freed at the walk's end (Huly QB-1396). The sessions went through a second
/// table, swapped in and destroyed, and each through an erase of it: 33 instructions more for the one session of a
/// registry and 84 for two (g++ 14, x86-64, -O3).
/// Out of line: a registry that ends with no session pays a test, and its destructor stays small enough to be inlined
/// where it was.
template <typename Table, typename Leaving>
QB_NOINLINE void
let_sessions_go(Table &sessions, Leaving const &leaving) noexcept {
    const auto owner_of = [](auto &entry) noexcept {
        return std::move(entry.second);
    };
    if (!ska::detailv10::slot_access::hand_out(sessions, owner_of, leaving)) [[unlikely]]
        let_sessions_go_under_a_walk(sessions, leaving);
}

/// The registry of an `io_handler`: its table and its cap, and all it holds and does besides. One object of the handler,
/// its private member `__registry__`, and no more: the program's server derives from the handler, so that every name the
/// handler declares is found, private or not, by an unqualified use in the server's class before a name the program
/// declared outside it -- a server whose program had a type `place` or `owner_t` no longer compiled where it used it
/// (Huly QB-1284). What follows is found by no class of the program's. All of it is public: the handler alone, and qb's
/// tests through its test peer, reach the member.
template <typename _Session>
struct session_registry {
    using session_map_t = qb::unordered_map<uuid, std::shared_ptr<_Session>>;
    using owner_t       = std::shared_ptr<_Session>;

    /// What the functions of qb that run a session's code read before they read the registry again.
    detail::registry_lifetime _registry_lifetime;
    session_map_t             _sessions;                               /**< Map of active sessions */
    std::size_t               _max_sessions = QB_DEFAULT_MAX_SESSIONS; /**< Maximum number of sessions allowed */
    /// What a broadcast reads once code of the program's it ran has returned: where its sending stops. The end of the
    /// owners it snapshot -- or their start, from the moment the registry is destroyed under it: no session after the one
    /// being served is asked or given anything, and a stop that is no longer the end of the owners is how the broadcast
    /// knows its registry is gone. A broadcast with no owner runs no code under which the registry could end.
    /// `room` is written with that stop, by the registry that ends, and read by nothing else: the size of the block it
    /// leaves to the broadcast, which frees it. A broadcast whose registry lives never reads it, and no longer copies
    /// it as it starts: two instructions of each (g++ 14, x86-64; Huly QB-1396).
    struct broadcast_mark {
        owner_t    *stop;
        std::size_t room; // not written before the registry's end
        explicit broadcast_mark(owner_t *end) noexcept
            : stop(end) {}
    };
    /**
     * @brief The block a broadcast snapshots the sessions' owners into, kept from one broadcast to the next.
     *
     * A broadcast sends to the sessions registered when it starts, and holds an owner of each while it does: a session
     * that leaves during it is still sent to. The owners are built in a block of raw storage for `_scratch_room` of
     * them that the registry keeps by this one pointer; outside a broadcast it holds none. The broadcast under way
     * leaves the address of its mark in `_broadcast` -- which is also what tells a broadcast made under it to snapshot
     * into a block of its own -- and lets its owners go from its own copy of the pointer: the last owner of a session
     * that left runs that session's destructor there, which may end the registry. The registry's destructor then moves
     * the mark's stop to the start of the block -- the broadcast gives nothing to another session -- and leaves the block
     * to that broadcast, which frees it and reads nothing of the registry.
     * @note Thread-affine: this handler is single-threaded by design (see class docs).
     */
    mutable owner_t        *_scratch      = nullptr;
    mutable std::size_t     _scratch_room = 0;
    mutable broadcast_mark *_broadcast    = nullptr;

    session_registry() = default;

    /// After `end_()`: the broadcast's block, which a destructor of a session's that broadcasts there takes when no
    /// broadcast is under way, freed -- or left to the broadcast this registry is destroyed under, whose mark says so: its
    /// stop moved to the start of the block, which is where that broadcast's owners begin. It serves no session more.
    /// Inlined in the handler's own, whose end it is: g++ kept it a call from there.
    QB_GNU_ALWAYS_INLINE ~session_registry() {
        if (_broadcast) {
            _broadcast->room = _scratch_room; // a broadcast is under way: the block is its own from here, with its size
            _broadcast->stop = _scratch;      // and it stops
        } else if (_scratch)
            std::allocator<owner_t>().deallocate(_scratch, _scratch_room);
    }

    /// A registry copied carries its sessions and its cap, and no index (Huly QB-1284): the index's places name one
    /// another, and copied as they are they named the source's -- freed with it, or changed under the copy. The
    /// destination lists its sessions again at its first broadcast that walks a sparse table; the broadcast's block is
    /// not carried either, nor a broadcast under way. No move operation is declared: a move copies, as in 3.3.0, whose declared
    /// destructor left none -- the source keeps its sessions, whose server() names it and whose end it must find, and
    /// its index with them.
    session_registry(session_registry const &other)
        : _sessions(other._sessions)
        , _max_sessions(other._max_sessions) {}

    /// The assignment lets the old sessions go outside the registry's table (Huly QB-1284): the incoming table is built
    /// first -- a copy that throws leaves the registry as it was --, then put in place, and the old one dies as a local,
    /// after the cap: a destructor of an old session that registers a session on its server, or takes one out, acts on
    /// the table the registry holds, never on one being assigned: the table's own assignment lets go of all it finds
    /// until it is empty, a session a destructor registered there meanwhile with the rest. The index is forgotten
    /// before, and again after them: what a broadcast of theirs listed -- unless one of their destructors ended the
    /// registry itself: nothing of it is read then, and the reference returned names an object that is gone, as the
    /// caller's own does.
    session_registry &
    operator=(session_registry const &other) {
        if (this != &other) {
            session_map_t incoming(other._sessions);
            forget_listed_();
            _sessions.swap(incoming);
            _max_sessions = other._max_sessions;
            detail::registry_lifetime::frame lifetime{&_registry_lifetime};
            incoming.clear(); // the old sessions die here, outside the registry's table
            if (!lifetime.destroyed())
                forget_listed_();
        }
        return *this;
    }

    /// Whether a session has output queued: the queue its `tcp::client` base exposes, whatever `out()` its class has.
    [[nodiscard]] static bool
    output_queued_([[maybe_unused]] _Session &session) noexcept {
        if constexpr (requires { qb::detail::part<tcp::client>(session).out().size(); })
            return qb::detail::part<tcp::client>(session).out().size() != 0;
        else
            return false;
    }

    /// The transport of a session that is being extracted. The session stops watching the descriptor first: it is its
    /// next owner's from here, and a session somebody still held -- a `shared_ptr` kept across a protocol upgrade --
    /// was dispatched for that owner's octets, failed the read of a transport it no longer had, and was told it had
    /// disconnected (Huly QB-1270). Output the session still has queued dies with it -- what was queued before its
    /// extracted hook ran (`queued`), or after: a hook that empties the queue drops that output all the same. A TLS
    /// stream is marked cut first, so that its next owner's close does not tell the peer it is whole (Huly QB-1270).
    /// The bound of a lingering close (`io::close_after_deliver()`) must not end the session under its new owner (Huly
    /// QB-1089): it is given up here, not before the extracted hook -- one that throws leaves the session registered, and
    /// its close bounded (Huly QB-1352).
    [[nodiscard]] static typename qb::detail::part_t<_Session, tcp::client>::transport_io_type
    take_transport_(_Session &session, bool queued) {
        if constexpr (requires { qb::detail::part<tcp::client>(session).cancel_linger(); })
            qb::detail::part<tcp::client>(session).cancel_linger();
        // The base's own stop(), through the base: a session may declare a `stop()` -- or a `base_io_t` -- of its own.
        if constexpr (requires { static_cast<detail::session_io_base_t<_Session> &>(session).stop(); })
            static_cast<detail::session_io_base_t<_Session> &>(session).stop();
        stop_inactivity_(session);
        detail::mark_cut_stream(qb::detail::part<tcp::client>(session).transport(), queued || output_queued_(session));
        return std::move(qb::detail::part<tcp::client>(session).transport());
    }

    /// The inactivity timer of a session that leaves its registry -- extracted, or held by somebody else when the
    /// registry ends --, stopped: its timeout would run a handler of a session that is over.
    static void
    stop_inactivity_([[maybe_unused]] _Session &session) noexcept {
        // Held past its extraction, its timeout ran and disconnected -- and told the server of
        // -- a session whose connection goes on under its next owner (Huly QB-1248). The
        // one the session names first (`inactivity_timer_t`: qbm-http's server sessions name their base template's, so
        // that a `use<S>::timeout` a session type keeps of its own is not taken for it), then the
        // `use<T>::timeout` base by its type, then the one a base template has, by deduction. Any other `with_timeout`
        // the session keeps, for something of its own, is left alone; a private one is out of reach, and stays armed.
        // The name is the mark only when it is public and names a `with_timeout` (`inactivity_name_::names_a_timer`):
        // any other member of that name is the program's, as in 3.3.0, and the base-by-type rules below apply. A named
        // `with_timeout` that is the session itself, or a type the session only converts to, is a compile error: no
        // base, a conversion reached another timer -- the named one is stopped through its `with_timeout`.
        if constexpr (inactivity_name_::names_a_timer_t<_Session>::value) {
            static_assert(inactivity_name_::usable_t<_Session>::value,
                          "inactivity_timer_t must name a public base of the session that is a with_timeout, or has exactly one: "
                          "the timer io_handler stops when the session leaves it, extracted or outliving its server");
            if constexpr (inactivity_name_::usable_t<_Session>::value) // refused above: its message the only error
                inactivity_name_::as_timer(static_cast<typename _Session::inactivity_timer_t &>(session)).setTimeout(qb::duration::zero());
        } else if constexpr (std::is_base_of_v<with_timeout<_Session>, _Session>) {
            if constexpr (requires { static_cast<with_timeout<_Session> &>(session); })
                static_cast<with_timeout<_Session> &>(session).setTimeout(qb::duration::zero());
        } else if constexpr (requires { stop_timer_(session); }) {
            stop_timer_(session);
        }
    }

    /// This registry ends, and somebody else still owns `session`, which its table held: the session ends with it
    /// (`detail::server_end_access`: what that means, in one place) and its inactivity timer stops -- no event of the
    /// loop reaches it again, and nothing it is asked reads the server. Only a session of `server`, this registry's: a
    /// registry that was copied holds the sessions of its source, whose server lives, and tells them nothing. A session
    /// class built on none of qb's io bases has no dispatch of qb's, and is told nothing either.
    static void
    end_held_([[maybe_unused]] _Session &session, [[maybe_unused]] const volatile void *server) noexcept {
        if constexpr (requires { detail::server_end_access::tell(static_cast<detail::session_io_base_t<_Session> &>(session)); }) {
            if (detail::server_end_access::told(static_cast<detail::session_io_base_t<_Session> &>(session)))
                return; // told once
            if constexpr (requires { detail::component_of(session).server(); }) {
                if (static_cast<const volatile void *>(std::addressof(detail::component_of(session).server())) != server)
                    return;
            }
            end_with_its_server_(session);
        }
    }

    /// A session whose server ended is told so, and its inactivity timer stops: one somebody else holds as the registry
    /// ends (`end_held_()`), or one whose own constructor ended the server it was given (`registerSession()`), which
    /// nobody holds and dies next -- its destructor, which may end the connection as a session's does, asks nothing of the
    /// server. Reads nothing of the registry.
    QB_NOINLINE QB_COLD static void
    end_with_its_server_([[maybe_unused]] _Session &session) noexcept {
        if constexpr (requires { detail::server_end_access::tell(static_cast<detail::session_io_base_t<_Session> &>(session)); }) {
            stop_inactivity_(session);
            detail::server_end_access::tell(static_cast<detail::session_io_base_t<_Session> &>(session));
        }
    }

    /// The inactivity timer a session has through a base template (a `with_timeout<B>` base for a B other than the
    /// session's own type), stopped through that base -- a session may declare a `setTimeout()` of its own that means
    /// something else. Two such bases make the deduction ambiguous: neither is stopped -- a session that keeps two
    /// names its inactivity timer (`inactivity_timer_t`).
    template <typename _Timed>
    static void
    stop_timer_(with_timeout<_Timed> &timer) noexcept {
        timer.setTimeout(qb::duration::zero());
    }

    /// The block for `count` owners: the one the registry keeps, made larger first when it holds fewer. An allocation
    /// that fails throws from here, before anything of the broadcast is in place.
    [[nodiscard]] owner_t *
    scratch_for_(std::size_t count) {
        if (_scratch_room < count) [[unlikely]]
            grow_scratch_(count);
        return _scratch;
    }

    QB_NOINLINE QB_COLD void
    grow_scratch_(std::size_t count) {
        std::allocator<owner_t> memory;
        owner_t *const          fresh = memory.allocate(count);
        if (_scratch)
            memory.deallocate(_scratch, _scratch_room);
        _scratch      = fresh;
        _scratch_room = count;
    }

    /// One broadcast that no other is under: the owners of the sessions registered now, in the registry's block, and
    /// the mark the registry's destructor moves. It sends up to the mark's stop, read again after each session: a
    /// comparison by order, since a stop moved to the start is behind the session being served. Its end lets the owners
    /// go up to their own end, from its own copy of the block's address -- a session's destructor may run there and end
    /// the registry -- and reads the mark before anything of the registry.
    struct broadcast_pass {
        session_registry *registry;
        owner_t          *first;
        owner_t          *last;
        broadcast_mark    mark;

        /// The owners are snapshot first -- which runs no code of the program's -- and the mark, whole, is given to the
        /// registry after: its stop is written once.
        QB_ALWAYS_INLINE explicit broadcast_pass(session_registry &of)
            : registry(&of)
            , first(of.scratch_for_(of._sessions.size()))
            , last(of.snapshot_into_(first))
            , mark{last} {
            // The address of a mark on the stack, stored in the registry: g++ 12 and later (-Wdangling-pointer, in -Wall)
            // cannot see that the pass takes it back at its end -- or that the registry is gone when it does not. A
            // false positive, silenced at this one store, as the frames of destructible.h do.
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#endif
            of._broadcast = &mark;
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic pop
#endif
        }
        broadcast_pass(broadcast_pass const &)            = delete;
        broadcast_pass &operator=(broadcast_pass const &) = delete;
        QB_ALWAYS_INLINE ~broadcast_pass() noexcept {
            for (owner_t *at = first; at != last; ++at)
                at->~owner_t(); // the last owner of a session that left: its destructor runs here
            if (mark.stop != last) [[unlikely]]
                std::allocator<owner_t>().deallocate(first, mark.room); // the registry is gone: the block is this broadcast's
            else
                registry->_broadcast = nullptr;
        }
    };

    /// A broadcast made under another -- from a session's handler or destructor that the first one ran --: its owners
    /// in a block of its own, freed at its end, and a frame on the registry's lifetime, which the registry's mark does
    /// not reach: it serves a session only while the registry lives (`sending()`), asked before each. Nothing of the
    /// registry is read after the code it runs.
    struct nested_pass {
        detail::registry_lifetime::frame lifetime;
        owner_t                         *first = nullptr;
        owner_t                         *last  = nullptr;
        const std::size_t                room;

        explicit nested_pass(session_registry &of)
            : lifetime{&of._registry_lifetime}
            , room(of._sessions.size()) {
            if (room)
                first = std::allocator<owner_t>().allocate(room);
            last = of.snapshot_into_(first);
        }
        nested_pass(nested_pass const &)            = delete;
        nested_pass &operator=(nested_pass const &) = delete;
        ~nested_pass() noexcept {
            for (owner_t *at = first; at != last; ++at)
                at->~owner_t();
            if (first)
                std::allocator<owner_t>().deallocate(first, room);
        }
        /// Whether `at` is a session still to serve: one of the owners, in a registry that lives.
        [[nodiscard]] bool
        sending(owner_t const *at) const noexcept {
            return at != last && !lifetime.destroyed();
        }
    };

    // The registry's table keeps every slot it grew to, and a walk of it reads them all: after a burst of sessions that
    // left, a broadcast would read the slots the burst filled. A broadcast that walks the table and finds it holding far
    // more slots than sessions -- 64 a session and 1024 more -- lists its sessions' ids in an index beside it, in the
    // order it met them, and from then on each id the registry takes in is listed after the others; a broadcast walks
    // that order, looks each id up and sends to what the table holds under it. An id is unlisted where the registry erases
    // its session, before the table does: a destructor that runs there and registers a successor under the same id lists
    // it again. The index's nodes never move (the table is node-based): each holds its place in the order. The ids are
    // unique in the index and in the table, so a broadcast that finds as many sessions as the table holds has found them
    // all, once each, whatever was done through sessions() and wherever the allocator put a session; one that finds fewer
    // -- a session put in through sessions() -- walks the table and lists it again. A session taken out through sessions() leaves its id
    // listed: a registration or an erase that finds more ids than twice the sessions drops those the table lacks, a lookup
    // each. The index is dropped once the sessions fill the table back -- 16 a session and 1024 more --, its storage given
    // back. A program that never broadcasts lists nothing. Nothing here rehashes the table: a caller's iterators into
    // sessions() stay valid.
    struct place {
        uuid   id;
        place *prev = nullptr;
        place *next = nullptr;
    };
    qb::unordered_map<uuid, place> _listed;
    place                         *_first       = nullptr;
    place                         *_last        = nullptr;
    bool                           _listed_kept = false;
    bool                           _ending      = false; ///< the registry is being destroyed: it registers nothing

    /// The part of a session that holds its place on the registry's list (`detail::registry_link`), when the session's
    /// class has one -- its `tcp::client<>` part --: the sessions this registry registered, as long as each lives.
    using linked_t                 = qb::detail::part_t<_Session, tcp::client>;
    static constexpr bool listing_ = requires(linked_t &part) { detail::registry_link_access::of(part); };
    struct no_list {};
    std::conditional_t<listing_, linked_t *, no_list> _registered{};

    [[nodiscard]] bool
    table_sparse_() const noexcept {
        return _sessions.bucket_count() > 64 * _sessions.size() + 1024;
    }

    [[nodiscard]] bool
    table_dense_() const noexcept {
        return _sessions.bucket_count() <= 16 * _sessions.size() + 1024;
    }

    /// Whether `owner` is the owner of the session that `part` is a base of.
    [[nodiscard]] static bool
    owns_(owner_t const &owner, linked_t const &part) noexcept {
        return owner && std::addressof(qb::detail::part<tcp::client>(*owner)) == std::addressof(part);
    }

    /// The key that the end of a session whose class names its id() is told by (Huly QB-1284): `ident`, the id it gives,
    /// where the table holds the session there -- or the key it was registered under (`registry_key::kept()`). An id alone
    /// does not tell: another session may have it since.
    [[nodiscard]] uuid
    key_at_its_end_(uuid const &ident, linked_t const &part) {
        if (const auto at = _sessions.find(ident); at != _sessions.end() && owns_(at->second, part))
            return ident;
        if constexpr (listing_) {
            uuid const &key = detail::registry_key::kept(part);
            if (const auto at = _sessions.find(key); at != _sessions.end() && owns_(at->second, part))
                return key;
        }
        return key_elsewhere_(ident, part);
    }
    /// The same, of a session under neither: the program moved it in sessions(), or took it out. One it moved is looked
    /// for, once. One that is not there takes nobody out: its server is told its id(), as in 3.3.0, unless another
    /// session is registered under that id; then the key it was registered under, and where that is another's too, an id
    /// that is nobody's.
    [[nodiscard]] QB_NOINLINE QB_COLD uuid
    key_elsewhere_(uuid const &ident, linked_t const &part) {
        for (auto const &[key, owner] : _sessions)
            if (owns_(owner, part))
                return key;
        if (!_sessions.contains(ident))
            return ident;
        if constexpr (listing_) {
            if (uuid const &registered = detail::registry_key::kept(part); !_sessions.contains(registered))
                return registered;
        }
        return generate_random_uuid();
    }

    std::pair<typename session_map_t::iterator, bool>
    emplace_session_(uuid const &ident, std::shared_ptr<_Session> const &session) {
        auto placed = _sessions.emplace(ident, session);
        if (placed.second && _listed_kept) {
            if (table_dense_())
                forget_listed_();
            else if (listed_(placed.first->first))
                trim_listed_();
        }
        return placed;
    }

    /// The registry's own erase: the id unlisted first, then the session's owner taken out of its entry, and the entry
    /// erased with nothing in it. The owner dies last, as this returns: when it was the session's last, the destructor
    /// finds the registry without that session and with the others -- by the registry's own order, whatever the table's
    /// erase does of a value and its slot -- and may end the registry, of which nothing is read after it. No code of the
    /// program's runs inside the table's erase.
    void
    erase_session_(uuid const &ident) {
        if (_listed_kept) {
            unlist_(ident);
            trim_listed_();
        }
        if (const auto at = _sessions.find(ident); at != _sessions.end()) {
            const owner_t leaving(std::move(at->second));
            _sessions.erase(at);
        }
    }

    void
    erase_session_(typename session_map_t::iterator at) {
        if (_listed_kept) {
            unlist_(at->first);
            trim_listed_();
        }
        const owner_t leaving(std::move(at->second));
        _sessions.erase(at); // the position it returns is not read
    }

    /// A session's end told to a server whose `disconnected()` is the program's, which runs its own code, then the
    /// registry's (`registry_key::tell_its_end()`). What it throws is contained here, logged as a teardown hook's, and
    /// the session, which has ended, taken out if it still is in the table (Huly QB-1352): it alone, looked for under
    /// `key`, the one it was registered by -- the program may have registered another there since. That code may also
    /// have ended the server: nothing of the registry is read then. Out of line and cold, as the hooks of a teardown are
    /// (`detail::run_teardown_hook()`): a session ends once.
    template <typename Tell>
    QB_NOINLINE QB_COLD void
    tell_the_program_(uuid const key, linked_t const &part, Tell const &tell) noexcept {
        detail::registry_lifetime::frame lifetime{&_registry_lifetime};
        try {
            tell();
        } catch (...) {
            if (lifetime.destroyed()) {
                detail::log_handler_exception("a server's disconnected()", "its server was destroyed by it: nothing of the server is read");
                return;
            }
            detail::log_handler_exception("a server's disconnected()", "the session leaves its registry");
            if (const auto at = _sessions.find(key); at != _sessions.end() && owns_(at->second, part))
                erase_session_(at);
        }
    }

    /// An id listed after the others, unless it is listed already (a session taken out through sessions() under it
    /// left its place). False when the index could not grow: it is dropped, and the broadcasts walk the table.
    bool
    listed_(uuid const &id) noexcept {
        try {
            auto [at, made] = _listed.try_emplace(id);
            if (made) {
                place &added                   = at->second;
                added.id                       = id;
                added.prev                     = _last;
                (_last ? _last->next : _first) = &added;
                _last                          = &added;
            }
            return true;
        } catch (...) {
            forget_listed_();
            return false;
        }
    }

    void
    unlist_(uuid const &id) noexcept {
        const auto at = _listed.find(id);
        if (at == _listed.end())
            return;
        unthread_(at->second);
        _listed.erase(at);
    }

    void
    unthread_(place &out) noexcept {
        (out.prev ? out.prev->next : _first) = out.next;
        (out.next ? out.next->prev : _last)  = out.prev;
    }

    /// The ids of sessions taken out through sessions(), once the index holds more than twice the sessions: those the
    /// table lacks are dropped, a lookup each.
    void
    trim_listed_() noexcept {
        if (!_listed_kept || _listed.size() <= 2 * _sessions.size())
            return;
        for (place *at = _first; at;) {
            place *const next = at->next;
            if (!_sessions.contains(at->id)) {
                const uuid id = at->id;
                unthread_(*at);
                _listed.erase(id);
            }
            at = next;
        }
    }

    void
    forget_listed_() noexcept {
        decltype(_listed)().swap(_listed); // its storage given back
        _first       = nullptr;
        _last        = nullptr;
        _listed_kept = false;
    }

    /// The owners of the sessions a broadcast sends to, built from `out` on in storage that holds as many as the table
    /// has sessions; returns the end. The walk of a table that is neither listed nor sparse is all a broadcast inlines:
    /// a table of at most 1 024 slots is never sparse, and walked whatever was listed beside it -- the table decides.
    /// Forced in line under MSVC too, with the pass's two ends: cl 19.51 kept this walk and the pass's end two calls.
    QB_ALWAYS_INLINE owner_t *
    snapshot_into_(owner_t *out) {
        if (_sessions.bucket_count() <= 1024 || (!_listed_kept && !table_sparse_())) [[likely]] {
            for (auto &[key, session] : _sessions)
                ::new (static_cast<void *>(out++)) owner_t(session);
            return out;
        }
        return snapshot_listed_(out);
    }

    /// The sessions a broadcast sends to, as they are when it starts: one that leaves during the broadcast is still sent
    /// to, one registered during it is not. Through the index: the ids in their order -- those the walk that started it
    /// met, in that walk's order, then in the order they came --, each looked up, an id the table lacks dropped; as many
    /// found as the table holds is all of them, once each. Fewer, or no index: the table walked, in its order -- the uuid
    /// hash's, the same on every platform of one byte order --, and listed when it is sparse.
    QB_NOINLINE owner_t *
    snapshot_listed_(owner_t *const out) {
        owner_t *last = out;
        if (_listed_kept) {
            for (place *at = _first; at;) {
                place *const next = at->next;
                if (const auto held = _sessions.find(at->id); held != _sessions.end()) {
                    ::new (static_cast<void *>(last++)) owner_t(held->second);
                } else {
                    const uuid id = at->id;
                    unthread_(*at);
                    _listed.erase(id);
                }
                at = next;
            }
            if (static_cast<std::size_t>(last - out) == _sessions.size())
                return last;
            while (last != out)
                (--last)->~owner_t(); // a session put in through sessions(): the table decides; none here is a last owner
            forget_listed_();
        }
        const bool listing = table_sparse_();
        _listed_kept       = listing;
        for (auto &[key, session] : _sessions) {
            ::new (static_cast<void *>(last++)) owner_t(session);
            if (_listed_kept)
                static_cast<void>(listed_(key)); // every id is the table's: nothing to trim
        }
        return last;
    }

    /// The registry's end: its sessions let go while all a destructor of theirs may reach of it lives -- the index is
    /// declared after the table and died before it, and so did the broadcast's block when it was a member vector --,
    /// outside its table, as clear_sessions() lets them go: a destructor of theirs finds the registry with no session,
    /// whatever it asks of it. And no session registered from then on: one a destructor registered there would die
    /// after what it reaches. registerSession() refuses it as past the cap: its transport closed, nothing allocated,
    /// nullptr.
    /// A session somebody else still owns does not die here: it ENDS here, with its server (`end_held_()`) -- once the
    /// table let all of its own go, each session found as it was in 3.3.0 by the destructors that run there. Those are
    /// the sessions on the registry's list (`end_registered_()`): every session it registered and that lives, whichever
    /// way it left the table, and a session the program put in the table itself and somebody else holds, listed as the
    /// table lets it go -- unless it is on another registry's list already, whose end it is. A session class with no
    /// place on a list (no `tcp::client<>` part) is told as the table lets it go.
    /// A session a destructor or a telling puts in the table meanwhile -- through sessions() or an assignment -- is let
    /// go in turn, while all of the registry lives, until nothing is left: a destructor that puts one in at every end of
    /// one never lets the registry finish.
    /// A registry with no session lets none go: its destructor keeps two tests, and the rest is out of line
    /// (`detail::let_sessions_go`, `end_registered_()`).
    /// Given the handler, whose member the registry is and whose class is the server's: the one argument both are read of.
    template <typename _Derived>
    static void
    end_(io_handler<_Derived, _Session> &handler) noexcept {
        session_registry &registry = handler.__registry__;
        if constexpr (listing_) {
            if (!registry._sessions.empty()) {
                registry._ending = true;
                detail::let_sessions_go(registry._sessions,
                                        [&registry](owner_t const &owner) noexcept { registry.template list_held_<_Derived>(owner); });
                if (registry._registered || !registry._sessions.empty()) [[unlikely]]
                    end_registered_(handler);
            } else if (registry._registered) [[unlikely]]
                end_registered_(handler);
        } else if (!registry._sessions.empty()) {
            registry._ending = true;
            do
                detail::let_sessions_go(registry._sessions, [&handler](owner_t const &owner) noexcept {
                    if (owner.use_count() > 1) [[unlikely]]
                        end_held_(*owner, server_of_(handler));
                });
            while (!registry._sessions.empty()); // a destructor put one in: let go as the others
        }
    }

    /// The server a handler is the base of, as an address to compare. A cast that asks for no access to that base: a server
    /// may keep it private and befriend the handler alone.
    template <typename _Derived>
    [[nodiscard]] static const volatile void *
    server_of_(io_handler<_Derived, _Session> &handler) noexcept {
        return (_Derived *) std::addressof(handler);
    }

    /// A session the table lets go at the end that somebody else holds, and that is on no list -- one the program made
    /// and put in the table --: listed, to be told with the others (`end_registered_()`). One on a list is told by the
    /// registry whose list it is. On a list it has a key, where its class names its id() (`registry_key`).
    template <typename _Derived>
    void
    list_held_(owner_t const &owner) noexcept {
        auto &part = qb::detail::part<tcp::client>(*owner);
        if (!detail::registry_link_access::listed(part) && owner.use_count() > 1) [[unlikely]] {
            if constexpr (io_handler<_Derived, _Session>::template __names_its_id__<_Session>())
                detail::registry_key::keep(part, part.id());
            detail::registry_link_access::link(part, _registered);
        }
    }

    /// The sessions on this registry's list once its table let go of its own: somebody else owns each -- taken out of the
    /// table through the registry or by the program, put in another table, held across this end. Each is taken off the
    /// list, then told (`end_held_()`): the first of the list each time, so that what telling one does to another -- its
    /// end, its registration, refused here -- leaves the list whole. What a destructor or a telling put in the table
    /// meanwhile, through sessions() or an assignment, is let go in turn, while all of the registry lives, until the
    /// table and the list are empty: a destructor that puts a session in at every end of one never lets it finish.
    template <typename _Derived>
    QB_NOINLINE QB_COLD static void
    end_registered_(io_handler<_Derived, _Session> &handler) noexcept {
        session_registry &registry = handler.__registry__;
        registry._ending           = true; // what telling one runs registers nothing here
        do {
            while (linked_t *const part = detail::registry_link_access::take_first(registry._registered))
                end_held_(static_cast<_Session &>(*part), server_of_(handler));
            if (!registry._sessions.empty())
                detail::let_sessions_go(registry._sessions,
                                        [&registry](owner_t const &owner) noexcept { registry.template list_held_<_Derived>(owner); });
        } while (registry._registered || !registry._sessions.empty());
    }
};

} // namespace detail

/**
 * @class io_handler
 * @ingroup Async
 * @brief Session manager for asynchronous IO
 *
 * This template class manages sessions for asynchronous IO operations.
 * It provides methods for registering, tracking, and unregistering sessions,
 * as well as utilities for broadcasting data to all or selected sessions.
 *
 * @note **Thread Safety:** This class is designed to be used within a single VirtualCore
 *       (single thread). The sessions map is accessed only from the thread that owns
 *       the `io_handler` instance. When used with `qb-core`, each server actor should
 *       have its own `io_handler` instance on its assigned VirtualCore. If you need
 *       to use this class in a multi-threaded context, each thread must have its own
 *       instance and sessions must not be shared between threads.
 *
 * @tparam _Derived The derived class type (CRTP pattern)
 * @tparam _Session The session class type
 */
template <typename _Derived, typename _Session>
class io_handler {
    /**
     * @brief Friendship declaration for the io base of the session class
     * @details
     * This gives the base I/O class of the session access to private members
     * of the io_handler, particularly the disconnected() method: the one of
     * - qb::io::async::io<_Derived>
     * - qb::io::async::input<_Derived>
     * - qb::io::async::output<_Derived>
     * - qb::io::async::file_watcher<_Derived>, directory_watcher<_Derived> or buffered_io<_Derived>
     * the session's class is built on -- found among its bases (`detail::session_io_base_t`), not by the member type
     * `base_io_t` of that class, which the program may have declared for something of its own (Huly QB-1284). A session
     * class built on none of qb's names its io base by that member type, as it was, or is the friend itself.
     */
    friend detail::session_io_base_t<_Session>;

protected:
    /**
     * @brief Handle a disconnected session - removes it from the sessions map.
     *
     * Called internally by the session's `dispose()` when a session disconnects.
     * Derived classes that override `disconnected(uuid)` to add custom logic
     * **MUST** call this base implementation to ensure the session is removed
     * from the sessions map and its shared_ptr is released. An override that throws
     * is contained and logged, and the registry removes the session itself (Huly QB-1352).
     *
     * @code
     * void disconnected(qb::uuid id) {
     *     // custom logic...
     *     io_handler<MyServer, MySession>::disconnected(id); // required
     * }
     * @endcode
     *
     * @param ident The UUID of the disconnected session
     */
    void
    disconnected(uuid ident) {
        __registry__.erase_session_(ident);
    }

private:
    friend struct detail::registry_key;

    /// Whether a session's class names its id itself. 3.3.0 registered a session by `session->id()`, and told its end by
    /// it: an id() that can be called and gives a uuid is the class's; any other is the program's, for something else.
    template <typename S>
    [[nodiscard]] static constexpr bool
    __names_its_id__() noexcept {
        if constexpr (std::is_same_v<qb::detail::part_t<S, tcp::client>, S>)
            return false; // a session built on none of qb's: its id() is the only one
        else if constexpr (requires(S &session) {
                               { session.id() } -> std::convertible_to<uuid>;
                           })
            return !requires { requires std::is_same_v<decltype(&S::id), decltype(&qb::detail::part_t<S, tcp::client>::id)>; };
        else
            return false;
    }
    /// The id a session is registered under: its class's own, or its `tcp::client<>` part's.
    template <typename S>
    [[nodiscard]] static decltype(auto)
    __id_of__(S &session) {
        if constexpr (__names_its_id__<S>())
            return static_cast<uuid>(session.id());
        else
            return qb::detail::part<tcp::client>(session).id();
    }
    /// The key of a session, asked of the one who has it: at its end, and after its registration's hook. `S` is the class its io base names, a
    /// base of the session's at times.
    template <typename S>
    [[nodiscard]] decltype(auto)
    __key_at_its_end__(S &session) {
        if constexpr (__names_its_id__<_Session>())
            return __registry__.key_at_its_end_(__id_of__(session), qb::detail::part<tcp::client>(session));
        else
            return qb::detail::part<tcp::client>(session).id();
    }

public:
    /**
     * @brief Type alias for the map of sessions
     *
     * Maps session UUIDs to shared pointers of session objects.
     */
    using session_map_t = qb::unordered_map<uuid, std::shared_ptr<_Session>>;

    /**
     * @brief Type alias for the session class
     */
    using IOSession = _Session;

    /**
     * @brief Default constructor
     */
    io_handler() = default;

    /// The sessions let go first, while all a destructor of theirs may reach of the registry lives
    /// (`detail::session_registry::end_()`); then the registry.
    ~io_handler() {
        detail::session_registry<_Session>::end_(*this);
    }

    /**
     * @brief Get the map of active sessions
     * @details A session the program takes out of it -- erased, moved out of its entry, the whole map swapped away, put
     *          in another server's map -- is still a session of its server, as one extracted through extractSession()
     *          is: held past that server's end, it ends with it, and nothing it is asked then reads the
     *          server. So does a session the program made and put in it, unless another server registered it.
     * @return Reference to the sessions map
     */
    [[nodiscard]] session_map_t &
    sessions() {
        return __registry__._sessions;
    }

    /// Let the current sessions go, all of them out of the registry's table before the first is destroyed. A destructor
    /// that broadcasts, walks `sessions()` or looks a session up finds none of those still to die: only the sessions
    /// registered since, which stay. `sessions().clear()` is the table's own, in the same order: a session a destructor
    /// registers stays there too, but until one does, those still to die are found and sent to.
    void
    clear_sessions() {
        session_map_t old;
        __registry__.forget_listed_();
        __registry__._sessions.swap(old);
        detail::registry_lifetime::frame lifetime{&__registry__._registry_lifetime};
        old.clear(); // a local no destructor reaches: that a successor stays is owed to the swap alone
        if (!lifetime.destroyed())
            __registry__.forget_listed_(); // a destructor may have broadcast while the old table was released
    }

    /**
     * @brief Get the current number of active sessions.
     * @return The number of sessions currently registered.
     */
    [[nodiscard]] std::size_t
    session_count() const noexcept {
        return __registry__._sessions.size();
    }

    /**
     * @brief Get the maximum number of sessions allowed.
     * @return The maximum number of sessions, or 0 if unlimited.
     */
    [[nodiscard]] std::size_t
    max_sessions() const noexcept {
        return __registry__._max_sessions;
    }

    /**
     * @brief Set the maximum number of sessions allowed.
     * @param max The maximum number of sessions. Set to 0 to disable the limit (not recommended for production).
     * @note This limit is checked when registering new sessions via `registerSession()`.
     *       If the limit is reached, `registerSession()` closes the incoming I/O and
     *       returns `nullptr` (it does not throw).
     */
    void
    set_max_sessions(std::size_t max) noexcept {
        __registry__._max_sessions = max;
    }

    /**
     * @brief Get a session by its UUID
     *
     * @param id The UUID of the session to retrieve
     * @return Shared pointer to the session, or nullptr if not found
     */
    [[nodiscard]] std::shared_ptr<_Session>
    session(uuid id) {
        auto it = __registry__._sessions.find(id);
        return (it != std::end(__registry__._sessions)) ? it->second : nullptr;
    }

    /**
     * @brief Register a new session.
     *
     * Creates and registers a new session backed by the given transport I/O object and
     * additional constructor arguments. The session is started immediately after
     * registration.
     *
     * @tparam Args Types of additional arguments forwarded to the session constructor.
     * @param new_io The transport I/O object (e.g. accepted socket) for the new session.
     * @param args  Additional arguments forwarded to the session constructor.
     * @return Pointer to the newly created session on success, or `nullptr` if the session limit has been reached
     *         or the registry is being destroyed (Huly QB-1284; in either case `new_io` is closed and no session is
     *         allocated), or the session's constructor ended this registry's server (see below), or the
     *         `on(_Session&)` hook extracted or replaced it, or threw -- the session
     *         then ends (`handler_error`, or the reason the hook ended it with before it threw; Huly
     *         QB-1283). A hook that ended it without throwing (`disconnect()`) gets it back: it is valid
     *         until its next dispatch disposes of it.
     *
     * @note **Session limit / DoS hardening.** If `max_sessions() > 0` and the registry is
     *       already full, this method closes `new_io` *before* any allocation takes place
     *       and returns `nullptr`. The previous implementation allocated and registered a
     *       `_Session` just to immediately `disconnect()` it, which amplified the cost of
     *       each rejected connection under a connection-flood scenario.
     *
     * @note **Usage.** The session limit can be configured via `set_max_sessions()` or by
     *       defining `QB_DEFAULT_MAX_SESSIONS` before including this header. The default is
     *       `0` (unlimited) for backward compatibility.
     *
     * @note **The session is constructed BEFORE it owns a socket.** The order below is
     *       fixed and is the only one possible — the session must exist before the accepted
     *       socket can be moved into it:
     *         1. `std::make_shared<_Session>(...)` — the session **constructor** runs here,
     *            against a default-constructed transport whose descriptor is `-1`;
     *         2. the accepted socket is moved into the transport of the session's `tcp::client` part — the real
     *            socket arrives, whatever the session's class declares under the name `transport`;
     *         3. that part's `start()` — the session is wired into the event loop;
     *         4. `_Derived::on(_Session&)` — called if the server defines it.
     *       So **anything that touches the descriptor must not go in the session's
     *       constructor**: `set_optval` (`TCP_NODELAY`, `SO_*`, keep-alive), `getsockname`,
     *       peer lookup and TLS handle access all silently address fd `-1` there — they
     *       fail, and nothing reports it. Do that work in the server's `on(_Session&)` hook
     *       (step 4), which exists for exactly this and runs with the socket installed.
     * @note **A hook that throws** (Huly QB-1283), or a `start()` of the session's class's own that does (Huly
     *       QB-1361), is contained here: logged, its session ended --
     *       `disconnect_reason::handler_error`, disposed of at its next dispatch -- and registration returns `nullptr`,
     *       as when the cap refuses. The caller goes on: an acceptor listening, an actor that hands sockets over
     *       serving the next -- a rethrow reached that actor's handler, and qb-core's fail-stop stopped its whole core.
     * @note **A session's constructor may end the server it is given** (Huly QB-1284), and so may its protocol's: nothing
     *       of the registry is read after it, the hook is not called, and registration returns `nullptr`. The session
     *       ends with that server and dies as this returns. `new_io` is left as it is -- it may be the server's own, an
     *       acceptor's accepted socket, and gone with it --: a socket of the caller's is still the caller's, open.
     */
    template <typename... Args>
    _Session *
    registerSession(typename qb::detail::part_t<_Session, tcp::client>::transport_io_type &&new_io, Args &&...args) {
        if (__registry__._ending) // a registry being destroyed takes no session in, refused as past the cap (end_(), Huly QB-1284)
            return new_io.close(), nullptr;
        // DoS hardening: the cap enforced *before* allocating -- `new_io` owns an open FD (and an `SSL*`), closed in O(1).
        if (__registry__._max_sessions > 0 && __registry__._sessions.size() >= __registry__._max_sessions) {
            new_io.close();
            return nullptr;
        }

        // The session's constructor -- its protocol's runs in it -- is given its server and may end it, as the hook below
        // may: one frame across both, declared before the session, which may die as this returns.
        detail::registry_lifetime::frame registry_frame{&__registry__._registry_lifetime};
        const auto                       session = std::make_shared<_Session>(static_cast<_Derived &>(*this), std::forward<Args>(args)...);
        if (registry_frame.destroyed()) [[unlikely]] {
            __registry__.end_with_its_server_(*session);
            return nullptr;
        }
        auto [it, inserted] = __registry__.emplace_session_(__id_of__(*session), session);

        if (!inserted) {
            new_io.close();
            return nullptr;
        }
        auto &registered = *session;
        auto &client     = qb::detail::part<tcp::client>(registered);
        // Its class may name its id() itself: its place keeps the key, for whoever has the session once that id() gives another.
        if constexpr (__names_its_id__<_Session>())
            detail::registry_key::keep(client, it->first);
        if constexpr (detail::session_registry<_Session>::listing_)
            detail::registry_link_access::link(client, __registry__._registered);
        client.transport() = std::move(new_io);
        // The class's own start(), as in 3.3.0, where it has one, then the server's hook. One that throws leaves a session
        // registered and half-configured, which the loop may not watch yet: it is ended (`handler_error`, its next
        // dispatch disposes of it) and registration reports no session (Huly QB-1283, QB-1361).
        [[maybe_unused]] const char *running = "a session's start()";
        try {
            if constexpr (requires { registered.start(); })
                registered.start();
            else
                client.start();
            if (registry_frame.destroyed())
                return nullptr;
            if constexpr (qb::has_on<_Derived, _Session &>) {
                running = "a server's on(Session&)";
                static_cast<_Derived &>(*this).on(registered);
            }
        } catch (...) {
            if (registry_frame.destroyed())
                return nullptr;
            // The base's own disconnect(int), through the base, as take_transport_() calls its stop(): a session may
            // declare a `disconnect()` of its own that means something else, or has another signature -- and so
            // its reason, read on the same base. What ended it before it threw keeps that end and its reason. A class
            // built on none of qb's io bases has no end qb can ask for: the exception is its program's, as in 3.3.0.
            using session_io_t = detail::session_io_base_t<_Session>;
            if constexpr (requires(session_io_t &io) {
                              io.disconnection_reason();
                              io.disconnect(0);
                          }) {
                qb::io::async::detail::log_handler_exception(running, "the session ends (handler_error), registration returns nullptr");
                auto &session_io = static_cast<session_io_t &>(registered);
                if (session_io.disconnection_reason() == 0)
                    session_io.disconnect(static_cast<int>(qb::io::async::event::disconnect_reason::handler_error));
                return nullptr;
            } else
                throw;
        }
        if constexpr (qb::has_on<_Derived, _Session &>) {
            if (registry_frame.destroyed())
                return nullptr;
            // The hook may have extracted or replaced the session: `session` alone keeps it alive
            // until this returns, so a pointer to it would dangle in the caller (Huly QB-306).
            const auto still = __registry__._sessions.find(__key_at_its_end__(registered));
            if (still == __registry__._sessions.cend() || still->second != session)
                return nullptr;
        }
        return std::addressof(registered);
    }

    /**
     * @brief Unregister a session
     *
     * Disconnects and eventually removes the session with the given UUID.
     *
     * @param ident The UUID of the session to unregister
     */
    void
    unregisterSession(uuid const &ident) {
        auto it = __registry__._sessions.find(ident);
        if (it != __registry__._sessions.cend()) {
            // The class's own disconnect(), as in 3.3.0, where it has one.
            if constexpr (requires { it->second->disconnect(); })
                it->second->disconnect();
            else
                qb::detail::part<tcp::client>(*it->second).disconnect();
        }
    }

    /**
     * @brief Extract a session's IO object
     *
     * Removes the session with the given UUID and returns its IO object. The session stops watching the
     * descriptor before it gives it away, and its inactivity timer stops -- the one it names (a public type
     * `inactivity_timer_t` naming a public base that is a `with_timeout`, or has exactly one as a base, stopped through
     * that `with_timeout`: a base a pointer to the session converts to -- one naming the session itself, or a type it
     * only converts to, does not compile --; any other member of that name -- one that names no `with_timeout`, a data
     * member, a private one -- is the program's, as in 3.3.0, and is left alone), else its public `use<T>::timeout`
     * base, else a base template's; `getTimeout()` reads 0 after: one that
     * is still held somewhere is never dispatched for it again, nor timed out (its own `disconnect()` still ends it).
     * What it had read and not consumed stays in its buffer -- only the IO object leaves.
     *
     * What the session's `on(event::extracted&&)` throws reaches the caller: nothing is extracted, and the session stays
     * registered as it was, a lingering close with its bound (since 3.4, Huly QB-1352).
     *
     * @param ident The UUID of the session to extract
     * @return A pair containing the IO object and a boolean indicating success
     */
    [[nodiscard]] std::pair<typename qb::detail::part_t<_Session, tcp::client>::transport_io_type, bool>
    extractSession(uuid const &ident) {
        const auto it = __registry__._sessions.find(ident);
        if (it == __registry__._sessions.cend())
            return {typename qb::detail::part_t<_Session, tcp::client>::transport_io_type{}, false};
        auto       keep_alive = it->second;
        const bool queued     = __registry__.output_queued_(*keep_alive); // before a hook can empty the queue (Huly QB-1270)
        if constexpr (qb::has_on<_Session, qb::io::async::event::extracted>) {
            // The hook may register or extract sessions: no iterator survives it (a rehash frees the
            // bucket array, an erase frees the node -- Huly QB-306). Look the session up again -- in a registry the
            // hook left alive: one that ended its server leaves nothing to read, and nothing was extracted from it
            // (Huly QB-1284); the session, which `keep_alive` alone still holds, dies with its transport as this returns.
            detail::registry_lifetime::frame lifetime{&__registry__._registry_lifetime};
            keep_alive->on(qb::io::async::event::extracted{});
            if (lifetime.destroyed())
                return {typename qb::detail::part_t<_Session, tcp::client>::transport_io_type{}, false};
            const auto still = __registry__._sessions.find(ident);
            if (still == __registry__._sessions.cend() || still->second != keep_alive)
                return {
                    typename qb::detail::part_t<_Session, tcp::client>::transport_io_type{}, false
                }; // extracted or replaced inside its hook
            auto t_io = __registry__.take_transport_(*keep_alive, queued);
            __registry__.erase_session_(still);
            return {std::move(t_io), true};
        } else {
            auto t_io = __registry__.take_transport_(*keep_alive, queued);
            __registry__.erase_session_(it);
            return {std::move(t_io), true};
        }
    }

public:
    /**
     * @brief Broadcast data to all sessions
     *
     * Sends the provided data to the sessions registered when the broadcast starts -- one that leaves during it is
     * still sent to -- until the registry ends: a session's `operator<<` that ends its server ends the broadcast, the
     * session being served given every operand and no other session anything. Each operand is given to a session
     * through its class's `operator<<`: a session class that declares one of its own receives the broadcast there, as
     * in 3.3 -- the writes qb makes for a session itself never go through it.
     *
     * @tparam _Args Types of data to send
     * @param args Data to send to all sessions
     * @return Reference to the derived object for method chaining
     */
    template <typename... _Args>
    _Derived &
    stream(_Args &&...args) {
        auto *const self = static_cast<_Derived *>(this);
        if (__registry__._broadcast) [[unlikely]] {
            typename detail::session_registry<_Session>::nested_pass pass{__registry__};
            for (auto *at = pass.first; pass.sending(at); ++at)
                (**at << ... << args);
            return *self;
        }

        typename detail::session_registry<_Session>::broadcast_pass pass{__registry__};
        for (auto *at = pass.first; at < pass.mark.stop; ++at)
            (**at << ... << args);
        return *self;
    }

    /**
     * @brief Broadcast data to selected sessions
     *
     * Sends the provided data to sessions that match the given predicate, as stream() does and until the registry
     * ends: no session is asked the predicate, or given anything, after the one under which the server ended.
     *
     * @tparam _Func Type of the selection predicate
     * @tparam _Args Types of data to send
     * @param func Predicate to select sessions to receive the data
     * @param args Data to send to selected sessions
     * @return Reference to the derived object for method chaining
     */
    template <typename _Func, typename... _Args>
    _Derived &
    stream_if(_Func const &func, _Args &&...args) {
        auto *const self = static_cast<_Derived *>(this);
        if (__registry__._broadcast) [[unlikely]] {
            typename detail::session_registry<_Session>::nested_pass pass{__registry__};
            for (auto *at = pass.first; pass.sending(at); ++at)
                if (func(**at))
                    (**at << ... << args);
            return *self;
        }

        typename detail::session_registry<_Session>::broadcast_pass pass{__registry__};
        for (auto *at = pass.first; at < pass.mark.stop; ++at)
            if (func(**at))
                (**at << ... << args);
        return *self;
    }

    /// A registry copied carries its sessions and its cap, and an assignment lets the old sessions go outside the table
    /// (`detail::session_registry`). No move operation is declared: a move copies, as in 3.3.0, whose declared
    /// destructor left none -- the source keeps its sessions, whose server() names it and whose end it must find.
    io_handler(io_handler const &)            = default;
    io_handler &operator=(io_handler const &) = default;

private:
    detail::session_registry<_Session> __registry__; /**< All of the handler's state, under one name (`detail::session_registry`) */

    template <typename>
    friend struct detail::session_registry; // its end is given the handler
    template <typename>
    friend struct io_handler_test_peer;
};

/// A door into a handler's registry for qb's own tests, declared here and defined by them alone; the product has no
/// definition of it.
template <typename Handler>
struct io_handler_test_peer;

} // namespace qb::io::async

#endif // QB_IO_ASYNC_IO_HANDLER_H
