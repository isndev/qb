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

#include <cstddef>
#include <span>
#include <type_traits>
#include <utility>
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
 *          its slots at most twice that, plus one. Before, each subscribe asked every subscriber whether it was alive
 *          and scanned them all for a duplicate, each unsubscribe walked them all. `Id` is `qb::ActorId`; a test's ids
 *          count what the list reads.
 *
 *          `publish()` is a publication's walk: it visits the ids the list held when it began, whatever its callback
 *          does to the list meanwhile -- the event it builds for each may have a constructor that subscribes,
 *          unsubscribes or publishes. It reads one number, `_plain`, and asks nothing else: a list that must be looked
 *          at first -- pruned, once every `kPublishesAPrune`, or walked with a test a slot, one being empty -- makes
 *          itself known through that number, and so does a walk under way to what changes the list.
 *          `publish_in_runs()` is that publication for a callback that walks the ids itself, and `publish()` is written
 *          on it.
 */
template <typename Id>
class subscriber_list {
public:
    static constexpr std::ptrdiff_t kPublishesAPrune = 1024; ///< the dead are reclaimed so often when nobody subscribes
    static constexpr unsigned       kWalksOverHoles  = 8;    ///< then the list is packed: a pack costs what about as many lose to the test

private:
    using table                               = ordered_table<Id, no_value>;
    static constexpr std::ptrdiff_t kReplaced = -1;

    table       _ids;
    std::size_t _prune_at = 1; ///< `add()` prunes first once the list holds this many
    /// The publications up to the next one that looks before it walks, that one included: the one that prunes, or the
    /// next one of all while a slot is empty. 0 while a publication walks `_ids`; `kReplaced` while one walks a table
    /// `_ids` has taken the place of.
    std::ptrdiff_t     _plain       = kPublishesAPrune;
    std::ptrdiff_t     _to_prune    = 0; ///< while a slot is empty: the publications up to the one that prunes, that one included; else 0
    unsigned           _holed_walks = 0; ///< the publications that walked over an empty slot since the list was last packed
    std::vector<table> _walked;          ///< the tables a publication under way walks, that a change of the list has left to it

    // Before `_ids` changes: nothing to do unless a publication walks it, or one that is over left tables behind.
    void
    leave_the_walked_one() {
        if (_plain <= 0 || !_walked.empty()) [[unlikely]]
            replace_the_walked_one();
    }
    // A publication that walks `_ids` keeps it as it is, its arrays where they are; a packed copy takes its place,
    // once: what the same publication changes next finds a list nobody walks.
    QB_NOINLINE void
    replace_the_walked_one() {
        if (_plain > 0)
            return _walked.clear();
        if (_plain == kReplaced)
            return;
        _walked.reserve(_walked.size() + 1);
        table copy(_ids);
        copy.close_ranks();
        _walked.push_back(std::move(_ids));
        _ids   = std::move(copy);
        _plain = kReplaced;
    }

    // `publish_in_runs()` when `_plain` says more than a count: the publication that prunes, those over an empty slot,
    // and one inside another: each id is a run of its own. The last prunes nothing and packs nothing: the outermost,
    // which put its count aside, knows nothing of an empty slot, and `remove()` leaves none to it. Both functions by
    // value: `publish_in_runs()` keeps its own in registers.
    template <typename F, typename Alive>
    QB_NOINLINE void
    publish_apart(F f, Alive alive) {
        auto const visit = [&f](Id const &id, no_value const &) {
            f(&id, &id + 1);
        };
        if (_plain == 0) // the one it is inside of walks the same table
            return _ids.for_each(visit);
        const bool     outermost = _plain != kReplaced;
        std::ptrdiff_t next      = kReplaced;
        if (outermost) {
            _walked.clear(); // of a publication that is over
            next = look();
            if (next == 0) {
                prune(alive);
                next = kPublishesAPrune;
            }
        }
        const std::size_t outer = _walked.size();
        _plain                  = 0;
        _ids.for_each(visit);
        if (_plain != 0) { // replaced under this walk, which is over
            _walked.erase(_walked.begin() + static_cast<std::ptrdiff_t>(outer), _walked.end());
            if (outermost && _to_prune != 0)
                next = packed_now(); // the empty slot was the walked one's
        }
        _plain = next;
    }

    // What the outermost publication finds: 0 when it is the one that prunes, else what `_plain` is once it is over.
    [[nodiscard]] std::ptrdiff_t
    look() noexcept {
        if (_to_prune <= 1) {
            _to_prune    = 0;
            _holed_walks = 0;
            return 0;
        }
        --_to_prune;
        if (!_ids.packed() && ++_holed_walks <= kWalksOverHoles)
            return 1;
        _ids.close_ranks();
        return packed_now();
    }
    [[nodiscard]] std::ptrdiff_t
    packed_now() noexcept {
        _holed_walks = 0;
        return std::exchange(_to_prune, 0);
    }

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
        if (!_ids.empty() && _ids.contains(who))
            return false;
        leave_the_walked_one();
        if (_ids.size() >= _prune_at)
            prune(alive);
        _ids.append(who);
        return true;
    }
    /// Visits `f(id)` for each subscriber, in the order they subscribed: with no hole no test, else one test a slot;
    /// nothing packed, nothing hashed. The callback changes nothing of the list it walks: `publish()` is the walk of one
    /// that does.
    template <typename F>
    void
    for_each(F f) const {
        _ids.for_each([f = std::move(f)](Id const &id, no_value const &) { f(id); });
    }
    /// A publication: visits `f(id)` for each subscriber the list holds now, in the order they subscribed, whatever `f`
    /// changes of it: what it adds or removes is the next publication's. @p f throws nothing.
    template <typename F, typename Alive>
    void
    publish(F f, Alive alive) {
        publish_in_runs(
            [&f](Id const *id, Id const *const last) {
                for (; id != last; ++id)
                    f(*id);
            },
            Alive(alive));
    }
    /// `publish()` for a callback that walks the ids itself, its loop and what it does to each id being then one
    /// function, whichever publication this is: `f(first, last)` is handed the subscribers the list holds now in runs
    /// `[first, last)`, each in the order they subscribed and the runs in that order -- all of them in one run unless
    /// the list must be looked at first, then one a run. A run is read where the walked table keeps its ids, an array
    /// that stays where it is whatever `f` changes of the list. Its two ends and not a `std::span`: a call passes two
    /// pointers in registers, a span in memory where the ABI is the Windows x64 one. @p f throws nothing.
    template <typename F, typename Alive>
    void
    publish_in_runs(F f, Alive alive) {
        std::ptrdiff_t const plain = _plain - 1;
        if (plain <= 0) [[unlikely]]
            return publish_apart(F(f), Alive(alive));
        _plain                        = 0;
        std::span<Id const> const ids = _ids.packed_keys();
        f(ids.data(), ids.data() + ids.size());
        _plain = plain;
    }
    /// Removes @p who, the others keeping their order. False when @p who is not in the list.
    bool
    remove(Id const &who) {
        leave_the_walked_one();
        if (!_ids.erase(who))
            return false;
        if (!_ids.packed()) {
            if (_plain == kReplaced)
                _ids.close_ranks(); // O(slots), for this one: see `publish_apart()`
            else if (_to_prune == 0)
                _to_prune = std::exchange(_plain, 1);
        }
        return true;
    }
    /// Removes every id @p alive says is dead, the others keeping their order; the next prune waits for twice what is
    /// left. Out of line: `add()` holds no register for it.
    template <typename Alive>
    QB_NOINLINE void
    prune(Alive &&alive) {
        static_assert(std::is_nothrow_invocable_r_v<bool, Alive &, Id const &>, "a prune's test may not throw");
        leave_the_walked_one();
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
 * **A publication reaches the actors subscribed when it began**, in the order they subscribed. `publish()`
 * builds one `Topic` for each, and the `Topic`'s constructor may call this bus -- subscribe, unsubscribe,
 * publish: what it changes, the next publication sees. In 3.3.0 a `Topic` whose constructor subscribed
 * could have the publication read freed memory.
 *
 * `subscribe()` prunes once the list has doubled since the last prune, `publish()` once every 1,024
 * publications; neither prunes per call (a prune on every publish measured at 10-14% of dispatch
 * throughput). The list holds at most twice what the last prune kept, plus one
 * (`detail::subscriber_list`; a subscribe and an unsubscribe find the subscriber by its id, O(1)
 * amortized, Huly QB-1284). `subscribe()` refuses an id that names no actor of this core -- another
 * core's, a broadcast one, an invalid one, a dead actor's -- and returns `false`. After an unsubscribe the
 * next eight publications test each slot; then the list is packed.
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
    detail::subscriber_list<qb::ActorId> _subscribers;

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
     * @brief Publish: build a `Topic` from `args` for every subscriber of now and push it.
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
        // bound belongs, and that is where it now is.
        //
        // The rare sweep of `subscriber_list::publish_in_runs()` is the belt-and-braces for the one case
        // `subscribe()` cannot cover: every subscriber dies and no new one ever arrives, so nothing
        // calls `subscribe()` again. At one sweep per 1,024 publications, its amortized cost is under a
        // thousandth of a hash lookup per subscriber per publish — unmeasurable — while still
        // guaranteeing the list converges to the live set. Pinned by
        // `PubSubDeadSubscribers.KilledSubscribersAreNeitherCountedNorPublishedTo`.
        //
        // The callback is handed a run of ids, not one of them: the loop over the subscribers and the push are one
        // function, which a plain publication calls once, and nothing else pushes a `Topic` from here. MSVC 19.51
        // puts a function of the push's size in its caller only where that caller is the one place it is called from:
        // a callback for one id, which the list calls from two places, was a call a subscriber, and so was the push
        // itself under a loop written here beside that callback, being called from both (Huly QB-1455).
        _subscribers.publish_in_runs(
            [&](qb::ActorId const *s, qb::ActorId const *const last) {
                for (; s != last; ++s)
                    this->template push<Topic>(*s, args...);
            },
            [this](qb::ActorId const s) noexcept { return this->is_actor_alive_or_activating(s); });
    }
};

/** @brief Alias for `PubSub` (snake_case, matching the rest of the patterns library). */
template <class Topic>
using pub_sub = PubSub<Topic>;

} // namespace qb

#endif // QB_CORE_PATTERNS_PUBSUB_H
