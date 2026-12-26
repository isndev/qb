/**
 * @file qb/core/DeathWatch.h
 * @brief Death watch: learn when another actor is really gone, whatever ended it.
 *
 * Defines `qb::DownReason` and `qb::DownEvent`, the event a watcher receives once the actor it watches
 * (`qb::Actor::watch()`) has been destroyed -- after its destructor ran, on any core, for any cause: a
 * `kill()`, an `onInit()` that failed or threw, the engine's shutdown. Watching an id that holds no actor answers at once.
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
 * @ingroup Actor
 */

#ifndef QB_DEATH_WATCH_H
#define QB_DEATH_WATCH_H

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string_view>
#include <type_traits>
#include <utility>
#include "detail/ordered_table.h"
#include "Event.h"

namespace qb {

/*!
 * @enum DownReason
 * @ingroup Actor
 * @brief Why a watched actor is gone.
 */
enum class DownReason : std::uint8_t {
    /// It was killed (`kill()`, a `KillEvent`, the engine's shutdown) and its destructor ran.
    killed,
    /// Its `onInit()` returned false, or did not complete before its activation deadline.
    init_failed,
    /// Its `onInit()` threw.
    init_threw,
    /// Its core had stopped when the watch reached it, so the actor cannot be there; or the core
    /// ended on an exception that escaped a handler, and its actors with it; or it stopped before it
    /// had the memory to send the notice of a death.
    core_stopped,
    /// No actor held the id when the watch reached its core: it never existed, or it was gone.
    unknown,
};

/// Number of `qb::DownReason` values.
inline constexpr std::size_t DownReasons = 5;

/*!
 * @brief The name of a `qb::DownReason`, for log lines.
 * @ingroup Actor
 */
[[nodiscard]] constexpr std::string_view
down_reason_name(DownReason const reason) noexcept {
    switch (reason) {
        case DownReason::killed:
            return "killed";
        case DownReason::init_failed:
            return "init_failed";
        case DownReason::init_threw:
            return "init_threw";
        case DownReason::core_stopped:
            return "core_stopped";
        case DownReason::unknown:
            return "unknown";
    }
    return "?";
}

/*!
 * @struct DownEvent
 * @ingroup Actor
 * @brief What a watcher receives, once, when an actor it watches (`qb::Actor::watch()`) is gone.
 * @details Delivered once the watched actor's destructor has run -- or at once, when no actor holds
 *          the id or its core has stopped; `getSource()` is the watched id too. Register it like any
 *          event -- `registerEvent<qb::DownEvent>(*this)` -- or it reaches the watcher as an
 *          `unhandled` dead letter.
 */
struct DownEvent : Event {
    ActorId    watched{};                   ///< the actor that is gone
    DownReason reason = DownReason::killed; ///< why

    DownEvent() = default;
    DownEvent(ActorId const gone, DownReason const why) noexcept
        : watched(gone)
        , reason(why) {}
};

namespace detail {

// The death watch's control events (Huly QB-51), each resolved by a core itself, never by an actor.
// A request and its withdrawal are addressed to the watched actor's CORE, not to the actor: a
// unicast to an actor still in its `onInit()` is stashed, and dropped with the stash if that fails.
// Every watch carries a ticket, a number its watcher's core gives it, and its answer carries it
// back: an exact id names one incarnation, but a logical service address is watched again across
// replacements, and the ticket tells an answer to an earlier watch from the answer to a later one.

/// A watch on its way to the watched actor's core: destination `BroadcastId(that core)`, source the
/// watcher.
struct WatchRequest : Event {
    ActorId       target{};   ///< the actor to watch
    std::uint64_t ticket = 0; ///< the watch's number, which its answer carries back

    WatchRequest() = default;
    WatchRequest(ActorId const watched, std::uint64_t const number) noexcept
        : target(watched)
        , ticket(number) {}
};
/// The withdrawal of a watch, same addressing.
struct UnwatchRequest : Event {
    ActorId target{}; ///< the actor no longer watched

    UnwatchRequest() = default;
    explicit UnwatchRequest(ActorId const watched) noexcept
        : target(watched) {}
};
/// The answer to a watch, on its way to the watcher: destination the watcher, source the watched
/// id. The watcher's core turns it into the `qb::DownEvent` it delivers -- if the watch it answers
/// is still open there, neither withdrawn by `unwatch()` nor answered already.
struct WatchDown : Event {
    DownReason    reason = DownReason::killed;
    std::uint64_t ticket = 0; ///< the ticket of the watch it answers

    WatchDown() = default;
    WatchDown(DownReason const why, std::uint64_t const number) noexcept
        : reason(why)
        , ticket(number) {}
};
/// A core that has stopped, to each core still running that watched one of its actors: each
/// answers (`core_stopped`) the watches it still holds open on that core.
/// Destination `BroadcastId(core)`, source `BroadcastId(stopped core)`.
struct CoreStopping : Event {};

/**
 * @brief The peers of one actor -- its watchers, or the actors it watches -- in the order they came, each with the
 *        ticket of its watch. It holds one at least: the table that keeps it drops it with its last peer.
 * @details An actor watched by its supervisor has one peer, and it stands in the object, with no allocation of its own.
 *          Up to `kFew` stand in an array, read in full to find one; one more moves them all to an `ordered_table`,
 *          which finds one in O(1) whatever their number. What a step reads is bounded either way. They go back to
 *          neither form: the object goes with its last peer.
 */
template <typename Id, typename Ticket>
class watch_peers {
    struct entry {
        Id     peer;
        Ticket ticket;
    };
    static_assert(std::is_trivially_copyable_v<entry>);
    using places = std::allocator_traits<std::allocator<entry>>;
    using table  = ordered_table<Id, Ticket>;

    static constexpr std::uint32_t kFew = 32;

    // The first place, or the table once there is one: a list that took the table keeps it, so the two share their bytes, and the
    // node is no larger for the link of a batch still to be told (`watcher_table`).
    union {
        entry  _one;
        table *_many;
    };
    entry       *_at;        ///< `&_one`, or the array
    std::uint8_t _count = 1; ///< the peers from `_at` on; none once `_many` holds them
    std::uint8_t _room  = 1; ///< the places from `_at` on; 0: `_many` holds the peers

    void
    drop_array() noexcept {
        if (std::allocator<entry> memory; _room > 1)
            places::deallocate(memory, _at, _room);
        _at = &_one;
    }
    // Every place is taken, or `_many` holds the peers. The next form is built whole beside the one it replaces: an
    // allocation that fails changes nothing.
    QB_NOINLINE bool
    grow(Id const &peer, Ticket const ticket) {
        if (_room == kFew) {
            auto many = std::make_unique<table>();
            many->reserve(2 * kFew);
            for (entry const *held = _at; held != _at + _count; ++held)
                many->append(held->peer, held->ticket);
            many->append(peer, ticket); // `insert()` has looked
            drop_array();
            _count = _room = 0;
            _many          = many.release();
            return true;
        }
        std::allocator<entry> memory;
        const auto            room  = static_cast<std::uint8_t>(_room == 1 ? 4 : _room * 2);
        entry *const          array = places::allocate(memory, room);
        std::uninitialized_copy(_at, _at + _count, array);
        std::construct_at(array + _count, entry{peer, ticket});
        drop_array();
        _at   = array;
        _room = room;
        ++_count;
        return true;
    }

public:
    DownReason reason = DownReason::killed; ///< what a batch still to be told says; here, in the bytes the counts leave

    watch_peers(Id const &peer, Ticket const ticket) noexcept
        : _one{peer, ticket} {
        _at = &_one;
    }
    /// The peers go with it: the one moved from holds none.
    watch_peers(watch_peers &&other) noexcept
        : _count(std::exchange(other._count, 0))
        , _room(std::exchange(other._room, 1))
        , reason(other.reason) {
        _at = other._at == &other._one ? &_one : other._at;
        if (!_room)
            _many = other._many;
        else if (_room == 1)
            std::construct_at(&_one, other._one);
        other._at = &other._one;
    }
    watch_peers &operator=(watch_peers &&) = delete;
    ~watch_peers() {
        if (!_room)
            delete _many;
        else
            drop_array();
    }
    /// The ticket of @p peer's watch, or null.
    [[nodiscard]] Ticket *
    find(Id const &peer) noexcept {
        if (!_room)
            return _many->find(peer);
        for (entry *held = _at, *const end = _at + _count; held != end; ++held)
            if (held->peer == peer)
                return &held->ticket;
        return nullptr;
    }
    /// Appends @p peer; one held already stays as it is: false then.
    bool
    insert(Id const &peer, Ticket const ticket) {
        if (!_room) [[unlikely]]
            return _many->insert(peer, ticket);
        entry *held = _at;
        for (entry *const end = held + _count; held != end; ++held)
            if (held->peer == peer)
                return false;
        if (_count == _room) [[unlikely]]
            return grow(peer, ticket);
        std::construct_at(held, entry{peer, ticket});
        ++_count;
        return true;
    }
    /// What `erase()` found: nothing of @p peer; its watch, others left; its watch, the last one -- the object is then
    /// the caller's to drop.
    enum class erased { none, one, last };
    /// Removes @p peer, the others keeping their order.
    [[nodiscard]] erased
    erase(Id const &peer) noexcept {
        if (!_room) {
            if (!_many->erase(peer))
                return erased::none;
            return _many->empty() ? erased::last : erased::one;
        }
        return erase_if(peer, [](Ticket const &) noexcept { return true; });
    }
    /// `erase()` when `let_go(ticket)` says so of @p peer's watch, `none` when it does not: the call may change the ticket
    /// it keeps. Looked for from the last one back: a watch opened for a moment is the last, and the entries passed on the
    /// way are the ones to move.
    template <typename LetGo>
    [[nodiscard]] erased
    erase_if(Id const &peer, LetGo &&let_go) noexcept {
        if (!_room) {
            Ticket *const held = _many->find(peer);
            return held != nullptr && let_go(*held) ? erase(peer) : erased::none;
        }
        entry *const end = _at + _count;
        for (entry *held = end; held != _at;) {
            if (!((--held)->peer == peer))
                continue;
            if (!let_go(held->ticket))
                return erased::none;
            if (--_count == 0)
                return erased::last;
            for (; held + 1 != end; ++held)
                *held = held[1];
            return erased::one;
        }
        return erased::none;
    }
    /// Removes the peers for which `remove(peer, ticket)` holds, the others keeping their order; true when none is left. The
    /// predicate may change the ticket of a peer it keeps, and adds none.
    template <typename F>
    bool
    remove_if(F &&remove) noexcept {
        if (!_room) {
            _many->erase_if(remove);
            return _many->empty();
        }
        std::uint8_t keep = 0;
        for (std::uint8_t i = 0; i != _count; ++i) {
            if (remove(_at[i].peer, _at[i].ticket))
                continue;
            if (i != keep)
                _at[keep] = _at[i];
            ++keep;
        }
        _count = keep;
        return keep == 0;
    }
    /// Visits `f(peer, ticket)` for each, in the order they came; the callback changes nothing of what it walks.
    template <typename F>
    void
    for_each(F &&f) const {
        if (!_room)
            _many->for_each([&f](Id const &peer, Ticket const &ticket) { f(peer, ticket); });
        else
            for (entry const *held = _at, *const end = _at + _count; held != end; ++held)
                f(held->peer, held->ticket);
    }
};

/**
 * @brief Who watches each actor of a core (`VirtualCore::_watchers_of`, Huly QB-1284): by watched actor, its watchers
 *        in the order their watches were registered, each with the ticket of its watch.
 * @details Opening a watch and withdrawing one look the watched actor up, then the watcher (`watch_peers`): O(1)
 *          expected, amortized, whatever the number of the actor's other watchers -- where the watchers of one actor
 *          were a vector, searched for the watcher before each push and walked whole by each withdrawal. One
 *          registration per watcher: a second request replaces its ticket where it stands. A withdrawal leaves the
 *          others in their order; the last one drops the actor's entry, so the table holds nothing for an actor nobody
 *          watches. `retire()` tells an actor's watchers once it is gone, in the order they registered. `Map` is
 *          `qb::unordered_map`; a test instantiates the table with ids that count what it reads.
 */
template <typename Id, typename Ticket, template <typename...> class Map, typename Key = Id>
class watcher_table {
    using peers = watch_peers<Id, Ticket>;
    struct batch : peers {
        using peers::peers;
        Key next{};
    };
    Map<Key, batch> _of;
    Key             _head{}, _tail{}; ///< the batches still to be told, first and last: by key, which the map's growth leaves valid

public:
    [[nodiscard]] bool
    empty() const noexcept {
        return _of.empty();
    }
    /// Registers @p watcher's watch of @p target under @p ticket, or replaces the ticket of the one it holds.
    void
    open(Key const &target, Id const &watcher, Ticket const ticket) {
        const auto it = _of.find(target);
        if (it == _of.end())
            _of.try_emplace(target, watcher, ticket);
        else if (!it->second.insert(watcher, ticket))
            *it->second.find(watcher) = ticket;
    }
    /// Withdraws @p watcher's watch of @p target, if it holds one. Of a target not retired: a batch still to be told is
    /// `retry()`'s, by its key.
    void
    withdraw(Key const &target, Id const &watcher) noexcept {
        const auto it = _of.find(target);
        if (it == _of.end())
            return;
        assert(!pending() || (!(_tail == target) && it->second.next == Key{}));
        if (it->second.erase(watcher) == peers::erased::last)
            _of.erase(it);
    }
    /// Tells @p key's watchers through `post(watcher, ticket)`, in the order they registered, and drops them. At the first that
    /// `post` refuses, or behind a batch already waiting, they wait their turn (`retry`), in their own node: nothing is
    /// allocated, and a later death does not pass an earlier one.
    template <typename Post>
    void
    retire(Key key, DownReason reason, Post &&post) noexcept {
        auto it = _of.find(key);
        if (it == _of.end())
            return;
        auto &group = it->second;
        if (_head == Key{}) {
            // One walk and one erase when all are told.
            std::size_t sent    = 0;
            bool        blocked = false;
            group.for_each([&](Id watcher, Ticket ticket) {
                if (blocked)
                    return;
                if (post(watcher, ticket))
                    ++sent;
                else
                    blocked = true;
            });
            if (!blocked) {
                _of.erase(it);
                return;
            }
            if (sent)
                group.remove_if([&](Id, Ticket) noexcept {
                    if (!sent)
                        return false;
                    --sent;
                    return true;
                });
            _head = key;
        } else {
            _of.find(_tail)->second.next = key;
        }
        group.reason = reason;
        _tail        = key;
    }

    /// Whether a batch waits to be told.
    [[nodiscard]] bool
    pending() const noexcept {
        return !(_head == Key{});
    }

    /// Tells the batches that wait through `post(key, reason, watcher, ticket)`, in order, until one is refused again.
    template <typename Post>
    void
    retry(Post &&post) noexcept {
        while (pending()) {
            auto  it      = _of.find(_head);
            auto &group   = it->second;
            bool  blocked = false;
            if (!group.remove_if([&](Id watcher, Ticket ticket) noexcept {
                    if (blocked)
                        return false;
                    blocked = !post(_head, group.reason, watcher, ticket);
                    return !blocked;
                }))
                return;
            _head = group.next;
            _of.erase(it);
        }
        _tail = {};
    }
};

/**
 * @brief The watches each actor of a core holds open, on any core (`VirtualCore::_watching`, Huly QB-1284): by
 *        watcher, the actors it watches in the order it opened the watches, each with the ticket of its watch.
 * @details Opening a watch, withdrawing one and the answer that closes one look the watcher up, then the target: O(1)
 *          expected, amortized, whatever the number of the watcher's other watches -- where its watches were a vector,
 *          scanned before each opening and walked whole by each withdrawal and each answer. An answer closes a watch
 *          only when the ticket it carries is the open watch's. What reads every watch of a watcher still does, in the
 *          order they were opened: its removal and a core's stop (`remove_if()`). A watch whose answer that stop has posted bears
 *          `answered` in its ticket until the answer closes it. `Map` is `qb::unordered_map`; a test instantiates the table with
 *          ids that count what it reads.
 */
template <typename Id, typename Ticket, template <typename...> class Map>
class open_watches {
    using peers = watch_peers<Id, Ticket>;
    Map<Id, peers> _of;

    // The watcher's entry leaves the map with its last watch. Whether a watch was removed.
    bool
    removed(typename Map<Id, peers>::iterator const it, typename peers::erased const what) noexcept {
        if (what == peers::erased::last)
            _of.erase(it);
        return what != peers::erased::none;
    }

public:
    /// The highest bit of a held ticket, which no ticket reaches: its answer is posted, not to be posted again.
    static constexpr Ticket answered = Ticket{1} << (std::numeric_limits<Ticket>::digits - 1);

    [[nodiscard]] bool
    empty() const noexcept {
        return _of.empty();
    }
    /// Opens @p watcher's watch of @p target under @p ticket; one it holds already stays as it is: false then.
    bool
    open(Id const &watcher, Id const &target, Ticket const ticket) {
        if (const auto it = _of.find(watcher); it != _of.end())
            return it->second.insert(target, ticket);
        _of.try_emplace(watcher, target, ticket);
        return true;
    }
    /// Withdraws @p watcher's watch of @p target: false when it held none.
    bool
    withdraw(Id const &watcher, Id const &target) noexcept {
        const auto it = _of.find(watcher);
        return it != _of.end() && removed(it, it->second.erase(target));
    }
    /// Withdraws @p watcher's watch of @p target when `let_go(ticket)` says so: each is looked up once. The call may
    /// change the ticket, and nothing else of these tables.
    template <typename LetGo>
    void
    withdraw_if(Id const &watcher, Id const &target, LetGo &&let_go) noexcept {
        if (const auto it = _of.find(watcher); it != _of.end())
            (void) removed(it, it->second.erase_if(target, let_go));
    }
    /// The ticket of @p watcher's watch of @p target, or null.
    [[nodiscard]] Ticket *
    find(Id watcher, Id target) noexcept {
        auto it = _of.find(watcher);
        return it == _of.end() ? nullptr : it->second.find(target);
    }

    /// Removes the watches of @p watcher for which `remove(target, ticket)` holds, in the order it opened them.
    template <typename Remove>
    void
    remove_if(Id watcher, Remove &&remove) noexcept {
        auto it = _of.find(watcher);
        if (it != _of.end() && it->second.remove_if(remove))
            _of.erase(it);
    }

    /// The same for every watcher: `remove(watcher, target, ticket)`.
    template <typename Remove>
    void
    remove_if(Remove &&remove) noexcept {
        for (auto it = _of.begin(); it != _of.end();) {
            auto &row = *it++;
            if (row.second.remove_if([&](Id target, Ticket &ticket) noexcept { return remove(row.first, target, ticket); }))
                _of.erase(row.first);
        }
    }

    /// Closes @p watcher's watch of @p target when its ticket is @p ticket, `answered` or not: false when no such watch is open.
    bool
    close(Id const &watcher, Id const &target, Ticket const ticket) noexcept {
        const auto it = _of.find(watcher);
        return it != _of.end()
               && removed(it, it->second.erase_if(target, [&](Ticket const &held) noexcept { return (held & ~answered) == ticket; }));
    }
    /// Visits `visit(watcher, target, ticket)` for each open watch: each watcher's in the order it opened them. The
    /// visit changes nothing of these tables -- no open, no withdrawal, no close: it sends, as the end of a core does.
    template <typename Visit>
    void
    for_each(Visit &&visit) const {
        for (auto const &[watcher, open] : _of)
            open.for_each([&](Id const &target, Ticket const &ticket) { visit(watcher, target, ticket); });
    }
};

} // namespace detail

} // namespace qb
#endif // QB_DEATH_WATCH_H
