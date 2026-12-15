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

#include <cstddef>
#include <cstdint>
#include <string_view>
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
    /// ended on an exception that escaped a handler, and its actors with it.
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
 * @brief Who watches each actor of a core (`VirtualCore::_watchers_of`, Huly QB-1284): by watched actor, its watchers
 *        in the order their watches were registered, each with the ticket of its watch.
 * @details Opening a watch and withdrawing one look the watched actor up, then the watcher (`ordered_table`): O(1)
 *          expected, amortized, whatever the number of the actor's other watchers -- where the watchers of one actor
 *          were a vector, searched for the watcher before each push and walked whole by each withdrawal. One
 *          registration per watcher: a second request replaces its ticket where it stands. A withdrawal leaves the
 *          others in their order; the last one drops the actor's entry, so the table holds nothing for an actor nobody
 *          watches. `take()` hands an actor's watchers over once it is gone, in the order they registered. `Map` is
 *          `qb::unordered_map`; a test instantiates the table with ids that count what it reads.
 */
template <typename Id, typename Ticket, template <typename...> class Map>
class watcher_table {
    Map<Id, ordered_table<Id, Ticket>> _of;

public:
    [[nodiscard]] bool
    empty() const noexcept {
        return _of.empty();
    }
    /// The number of @p target's watchers.
    [[nodiscard]] std::size_t
    watchers(Id const &target) const noexcept {
        const auto it = _of.find(target);
        return it == _of.end() ? 0 : it->second.size();
    }
    /// Registers @p watcher's watch of @p target under @p ticket, or replaces the ticket of the one it holds.
    void
    open(Id const &target, Id const &watcher, Ticket const ticket) {
        _of[target].insert_or_assign(watcher, ticket);
    }
    /// Withdraws @p watcher's watch of @p target, if it holds one.
    void
    withdraw(Id const &target, Id const &watcher) noexcept {
        const auto it = _of.find(target);
        if (it == _of.end())
            return;
        it->second.erase(watcher);
        if (it->second.empty())
            _of.erase(it);
    }
    /// Removes @p target's watchers from the table, then hands each to `visit(watcher, ticket)`, in the order they
    /// registered.
    template <typename Visit>
    void
    take(Id const &target, Visit &&visit) {
        const auto it = _of.find(target);
        if (it == _of.end())
            return;
        ordered_table<Id, Ticket> watchers;
        watchers.swap(it->second);
        _of.erase(it);
        watchers.for_each(visit);
    }
};

/**
 * @brief The watches each actor of a core holds open, on any core (`VirtualCore::_watching`, Huly QB-1284): by
 *        watcher, the actors it watches in the order it opened the watches, each with the ticket of its watch.
 * @details Opening a watch, withdrawing one and the answer that closes one look the watcher up, then the target: O(1)
 *          expected, amortized, whatever the number of the watcher's other watches -- where its watches were a vector,
 *          scanned before each opening and walked whole by each withdrawal and each answer. An answer closes a watch
 *          only when the ticket it carries is the open watch's. What reads every watch of a watcher still does, in the
 *          order they were opened: its removal (`take()`) and a core's stop (`for_each()`). `Map` is `qb::unordered_map`;
 *          a test instantiates the table with ids that count what it reads.
 */
template <typename Id, typename Ticket, template <typename...> class Map>
class open_watches {
    Map<Id, ordered_table<Id, Ticket>> _of;

public:
    [[nodiscard]] bool
    empty() const noexcept {
        return _of.empty();
    }
    /// The number of @p watcher's open watches.
    [[nodiscard]] std::size_t
    watches(Id const &watcher) const noexcept {
        const auto it = _of.find(watcher);
        return it == _of.end() ? 0 : it->second.size();
    }
    /// Whether @p watcher holds a watch of @p target open.
    [[nodiscard]] bool
    holds(Id const &watcher, Id const &target) const noexcept {
        const auto it = _of.find(watcher);
        return it != _of.end() && it->second.contains(target);
    }
    /// Opens @p watcher's watch of @p target under @p ticket; one it holds already stays as it is: false then.
    bool
    open(Id const &watcher, Id const &target, Ticket const ticket) {
        return _of[watcher].insert(target, ticket);
    }
    /// Withdraws @p watcher's watch of @p target: false when it held none.
    bool
    withdraw(Id const &watcher, Id const &target) noexcept {
        const auto it = _of.find(watcher);
        if (it == _of.end() || !it->second.erase(target))
            return false;
        if (it->second.empty())
            _of.erase(it);
        return true;
    }
    /// Closes @p watcher's watch of @p target when its ticket is @p ticket: false when no such watch is open.
    bool
    close(Id const &watcher, Id const &target, Ticket const ticket) noexcept {
        const auto it = _of.find(watcher);
        if (it == _of.end())
            return false;
        Ticket const *const held = it->second.find(target);
        if (held == nullptr || *held != ticket)
            return false;
        it->second.erase(target);
        if (it->second.empty())
            _of.erase(it);
        return true;
    }
    /// Removes @p watcher's watches from the table, then hands each to `visit(target, ticket)`, in the order opened.
    template <typename Visit>
    void
    take(Id const &watcher, Visit &&visit) {
        const auto it = _of.find(watcher);
        if (it == _of.end())
            return;
        ordered_table<Id, Ticket> open;
        open.swap(it->second);
        _of.erase(it);
        open.for_each(visit);
    }
    /// Visits `visit(watcher, target, ticket)` for each open watch: each watcher's in the order it opened them.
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
