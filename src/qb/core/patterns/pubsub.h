/**
 * @file qb/core/patterns/pubsub.h
 * @brief `PubSub<Topic>` — a per-core publish/subscribe bus (no coroutine needed).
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
 * @ingroup Patterns
 */

#ifndef QB_CORE_PATTERNS_PUBSUB_H
#define QB_CORE_PATTERNS_PUBSUB_H

#include <algorithm>
#include <cstddef>
#include <vector>
#include <qb/core/Actor.h>
#include <qb/core/detail/ordered_table.h>

namespace qb {

namespace detail {

/**
 * @brief The subscribers of a `PubSub` bus (Huly QB-1284), in the order they subscribed (`ordered_table`).
 * @details `add()` and `remove()` look the subscriber up by its id, O(1) expected and amortized, whatever the number
 *          of the others; a removal leaves the others in the order they subscribed. The dead are reclaimed by
 *          `prune()`, one walk that keeps the order, which `add()` runs only once the list has doubled since the last
 *          prune kept what it kept: a prune of n entries follows at least n / 2 adds, so a subscribe pays O(1) alive
 *          checks amortized, and between two prunes the list holds at most twice the entries the last one kept, plus
 *          one -- each of them alive then, so at most 2 (L + D) + 1 for L subscribers alive now and D dead since --,
 *          its slots at most twice that, plus one. A publication walks the slots (`for_each()`): with no hole no test,
 *          else one test a slot; no pack and no hash -- an unsubscribe's hole is packed once the holes outnumber the
 *          subscribers, or by the next prune. Before,
 *          each subscribe asked every subscriber whether it was alive and scanned them all for a duplicate, each
 *          unsubscribe walked them all. `Id` is `qb::ActorId`; a test's ids count what the list reads.
 */
template <typename Id>
class subscriber_list {
    ordered_table<Id, no_value> _ids;
    std::size_t                 _prune_at = 1; ///< `add()` prunes first once the list holds this many

public:
    /// The subscribers held, dead ones not yet reclaimed included.
    [[nodiscard]] std::size_t
    size() const noexcept {
        return _ids.size();
    }
    /// The slots held, holes included: the bound on them is stated, and a case reads it here (no product caller).
    [[nodiscard]] std::size_t
    slots() const noexcept {
        return _ids.slots();
    }
    /// Appends @p who unless it is in the list, after a prune when the list has doubled since the last one;
    /// @p alive tells a live id from a dead one. False when @p who was in the list already.
    template <typename Alive>
    bool
    add(Id const &who, Alive &&alive) {
        if (_ids.contains(who))
            return false;
        if (_ids.size() >= _prune_at)
            prune(alive);
        return _ids.insert(who);
    }
    /// Visits `f(id)` for each subscriber, in the order they subscribed: with no hole no test, else one test a slot;
    /// nothing packed, nothing hashed. The callback changes nothing of the list it walks.
    template <typename F>
    void
    for_each(F f) const {
        _ids.for_each([f = std::move(f)](Id const &id, no_value const &) { f(id); });
    }
    /// Removes @p who, the others keeping their order. False when @p who is not in the list.
    bool
    remove(Id const &who) noexcept {
        return _ids.erase(who);
    }
    /// Removes every id @p alive says is dead, the others keeping their order; the next prune waits for twice what is
    /// left.
    template <typename Alive>
    void
    prune(Alive &&alive) {
        static_assert(std::is_nothrow_invocable_r_v<bool, Alive &, Id const &>, "a prune's test may not throw");
        _ids.erase_if([&alive](Id const &id, no_value const &) noexcept { return !alive(id); });
        _prune_at = 2 * _ids.size() > 1 ? 2 * _ids.size() : 1;
    }
};

} // namespace detail

/**
 * @class PubSub
 * @ingroup Patterns
 * @brief Per-core publish/subscribe bus for a single topic event type.
 * @tparam Topic The event type published on this bus.
 * @details A per-`VirtualCore` `ServiceActor`: add one with `core(i).addActor<qb::PubSub<Topic>>()`.
 * Same-core actors reach it via `getService<qb::PubSub<Topic>>()`: a subscriber calls
 * `subscribe(id())` (and registers a `Topic` handler); a publisher calls `publish(args…)` to fan a
 * freshly built `Topic` event out to every current subscriber. Per-core by design — a publication
 * reaches subscribers on the bus's own core only; add a bus per core for cross-core topics.
 *
 * **A subscriber that dies without `unsubscribe()` stays in the list until the next prune.** Until
 * then every publication pushes a `Topic` to it that no actor receives, and the core reports a
 * `not_found` dead letter for each: to its dead-letter hook and its counter each time, in its log for
 * the first `VirtualCore::kDeadLetterLogFirst` of them and then at each power of two. A publication
 * that reaches a subscriber killed earlier in the same pass, before its removal, is reported by
 * nothing (`DeadLetter.h`). `subscriber_count()` does not count a dead subscriber. `unsubscribe()`
 * before dying is what leaves nothing behind.
 *
 * **A subscriber whose `onInit()` still runs is kept, and what it is sent waits for it.** A prune
 * keeps every id `is_actor_alive_or_activating()` accepts -- an actor that subscribes in its constructor
 * or in its `onInit()`, whatever it adds there, one that is Activating, one that is active -- and
 * `subscriber_count()` counts it. A publication to it is an event to an activating actor: the core
 * holds it and delivers what it holds, in order, once the `onInit()` completes -- up to
 * `VirtualCore::kActivationStashCap` events; the next one fails the activation, loudly (a CRIT line, a
 * `stash_overflow` dead letter, an `init_failed` one for each event held). Subscribe once `onInit()`'s
 * awaits are done, unless what is published meanwhile is wanted on activation and fits that bound.
 *
 * `subscribe()` prunes once the list has doubled since the last prune, `publish()` once every
 * `kPruneEveryPublishes` publishes; neither prunes per call (a prune on every publish measured at
 * 10-14% of dispatch throughput). The list holds at most twice what the last prune kept, plus one
 * (`detail::subscriber_list`; a subscribe and an unsubscribe find the subscriber by its id, O(1)
 * amortized, Huly QB-1284). `subscribe()` refuses an id that names no actor of this core -- another
 * core's, a broadcast one, an invalid one, a dead actor's -- and returns `false`. A publication walks the subscribers in
 * the order they subscribed, whatever was removed; after an unsubscribe it tests each slot until the
 * next prune, at most `kPruneEveryPublishes` publications later, which packs the list.
 * @code
 * struct PriceTick : qb::Event { explicit PriceTick(int p) : price(p) {} int price; };
 * struct Feed : qb::Actor { // The bus and the actors using it share a core.
 *     void on(PriceTick const &tick) { (void) tick.price; }
 *     void subscribe() { registerEvent<PriceTick>(*this); getService<qb::PubSub<PriceTick>>()->subscribe(id()); }
 *     void publish(int price) { getService<qb::PubSub<PriceTick>>()->publish(price); } };
 * @endcode
 */
template <class Topic>
class PubSub : public qb::ServiceActor<PubSub<Topic>> {
    /// One amortized sweep every N publishes — see `publish()` for why this is not per-publish.
    static constexpr std::size_t kPruneEveryPublishes = 1024;

    detail::subscriber_list<qb::ActorId> _subscribers;
    std::size_t                          _publishes_to_prune = kPruneEveryPublishes;

    /// Drop ids that name no live actor of this core (one still in its `onInit()` is kept).
    QB_NOINLINE QB_COLD void
    prune_dead() {
        _subscribers.prune([this](qb::ActorId s) noexcept { return this->is_actor_alive_or_activating(s); });
    }

public:
    qb::io::async::task<bool>
    onInit() override {
        co_return true;
    }

    /**
     * @brief Subscribe an actor (idempotent). It must register a `Topic` handler to receive.
     * @return true when the next publication reaches @p who, now or once its `onInit()` completes: subscribed, or
     *         subscribed already. false, and nothing changes, when it cannot: @p who names no actor of this core --
     *         another core's id (the bus reaches its own core only: add a bus on that core), a broadcast id, an invalid
     *         one -- or an actor that is dead, killed, or whose activation has failed. What it accepts is what
     *         publications are delivered to until it unsubscribes or dies; an `onInit()` that fails later is a death.
     */
    bool
    subscribe(qb::ActorId who) {
        if (!this->is_actor_alive_or_activating(who))
            return false; // one lookup by the id, off the publication's path (Huly QB-1284)
        // A duplicate is found by its id; a new subscriber is appended, after a prune when the list
        // has doubled since the last one (Huly QB-1284): a prune of n ids follows n / 2 subscribes at
        // least, so no subscribe walks the others unless it pays for itself. The prune keeps what
        // this test accepts, its caller in its own onInit() included; an exact instance id stops naming one at its
        // death even when its slot is reused, and a logical service address follows the current
        // incarnation. This is the only place `_subscribers` can grow, so it is where the bound belongs.
        _subscribers.add(who, [this](qb::ActorId s) noexcept { return this->is_actor_alive_or_activating(s); });
        return true;
    }
    /** @brief Unsubscribe an actor (no-op if not subscribed): found by its id, the others keeping their order. */
    void
    unsubscribe(qb::ActorId who) {
        _subscribers.remove(who);
    }
    /**
     * @brief Number of id slots the bus is holding, live or not — a diagnostic, not a subscriber
     *        count.
     * @details `subscriber_count()` answers "who will receive the next publish"; this answers "how
     *          much bookkeeping is the bus carrying". They differ exactly by the dead ids not yet
     *          reclaimed, so this is what a test asserts on to prove the list stays bounded as
     *          subscribers churn — the invariant `subscribe()`'s prune exists to guarantee.
     */
    [[nodiscard]] std::size_t
    tracked_slot_count() const noexcept {
        return _subscribers.size();
    }

    /** @brief Number of subscribers a publication is delivered to: those a prune keeps, one still in its `onInit()` included. */
    [[nodiscard]] std::size_t
    subscriber_count() const noexcept {
        std::size_t alive = 0;
        _subscribers.for_each([this, &alive](qb::ActorId const s) { alive += this->is_actor_alive_or_activating(s) ? 1 : 0; });
        return alive;
    }

    /**
     * @brief Publish: build a `Topic` from `args` and push a copy to every subscriber.
     * @tparam Args Constructor arguments for `Topic` (or a `Topic` to copy).
     */
    template <class... Args>
    void
    publish(Args const &...args) {
        // NOTE ON WHERE THE PRUNING LIVES. A killed subscriber never gets to call `unsubscribe()`,
        // so dead ids have to be reclaimed somewhere — but NOT here. Pruning on every publish cost
        // a measured 10-14% of dispatch throughput (one hash lookup per subscriber per publish,
        // plus a second traversal to compact), which is not a price a fan-out hot path should pay
        // for bookkeeping. `_subscribers` only ever GROWS in `subscribe()`, so that is where the
        // bound belongs, and that is where it now is. The walk below packs nothing and hashes nothing:
        // with no hole one push a subscriber; after an unsubscribe one test a slot more, until the next
        // prune -- the sweep below at the latest -- or the holes outnumber the subscribers (QB-1284).
        //
        // The rare sweep below is the belt-and-braces for the one case `subscribe()` cannot cover:
        // every subscriber dies and no new one ever arrives, so nothing calls `subscribe()` again.
        // At one sweep per `kPruneEveryPublishes`, its amortized cost is under a thousandth of a
        // hash lookup per subscriber per publish — unmeasurable — while still guaranteeing the
        // list converges to the live set. Pinned by
        // `PubSubDeadSubscribers.KilledSubscribersAreNeitherCountedNorPublishedTo`.
        if (--_publishes_to_prune == 0) [[unlikely]] {
            _publishes_to_prune = kPruneEveryPublishes;
            prune_dead();
        }
        _subscribers.for_each([&](qb::ActorId const s) { this->template push<Topic>(s, args...); });
    }
};

/** @brief Alias for `PubSub` (snake_case, matching the rest of the patterns library). */
template <class Topic>
using pub_sub = PubSub<Topic>;

} // namespace qb

#endif // QB_CORE_PATTERNS_PUBSUB_H
