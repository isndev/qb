/**
 * @file qb/core/patterns/idempotency.h
 * @brief Responder-side request de-duplication for the `ask` pattern (exactly-once effects).
 *
 * `ask_retry` re-sends a request with a fresh `correlation_id` per attempt, so a reply lost to a
 * timeout makes the responder run the side effect twice. Carry a **stable** `idempotency_key` on
 * the request (preserved across retries, since each attempt copies the request) and let the
 * responder de-duplicate by it: the first request computes and caches the response; a repeat with
 * the same key replays the cached response without re-running the effect.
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

#ifndef QB_CORE_PATTERNS_IDEMPOTENCY_H
#define QB_CORE_PATTERNS_IDEMPOTENCY_H

#include <memory>
#include <cstddef>
#include <list>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>
#include <qb/core/Actor.h>
#include "request.h" // ask_event_type

namespace qb {

/**
 * @concept idempotent_event
 * @ingroup Patterns
 * @brief A `qb::Request`-style exchange that also carries a stable `idempotency_key`.
 * @details Add an `idempotency_key` field to your `Request<Resp>` subtype (any hashable, default-
 *          constructible type — typically `std::uint64_t`). The default-valued key means "no key"
 *          and is never de-duplicated (every such request runs the effect).
 */
template <class E>
concept idempotent_event = ask_event_type<E> && requires(E e) {
    e.response;
    e.idempotency_key;
};

/**
 * @brief Whether the destructor of a `Reply` never reaches the `dedup_map` that held it: it may then die where it stands.
 * @ingroup Patterns
 * @details A `dedup_map` lets a reply die only once the map is whole again, which costs a replacement and a `clear()` a few
 *          moves. A reply whose destructor calls nothing of the program's needs none of it. The compiler tells for a
 *          trivially copyable type, and for the standard strings, and vectors of such replies, with the standard allocator.
 *          It cannot look into any other: a program says it of its own aggregate of those, before the first use of the map.
 * @code
 * struct Receipt { double amount; std::string note; };
 * template <> inline constexpr bool qb::dedup_reply_dies_quietly<Receipt> = true;
 * @endcode
 *          Said of a reply whose destructor does call `find()` or `put()` on the map, it has them read a map half changed.
 */
template <typename Reply>
inline constexpr bool dedup_reply_dies_quietly = std::is_trivially_copyable_v<Reply>;

template <typename Char, typename Traits>
inline constexpr bool dedup_reply_dies_quietly<std::basic_string<Char, Traits, std::allocator<Char>>> = true;

template <typename T>
inline constexpr bool dedup_reply_dies_quietly<std::vector<T, std::allocator<T>>> = dedup_reply_dies_quietly<T>;

/**
 * @class dedup_map
 * @ingroup Patterns
 * @brief A bounded **LRU** cache of `key → response`, the store behind `answer_idempotent`.
 * @tparam Key The idempotency key type (hashable, equality-comparable).
 * @tparam Resp The cached response payload.
 * @details Holds at most `capacity` entries; inserting beyond it evicts the least-recently-used
 *          entry. `find` counts as a use (promotes to most-recently-used). Core-local (single
 *          thread) — no locking, matching the actor model. Use it as a responder member.
 *          A value dies with the map whole -- evicted or replaced once the new value is in, cleared or
 *          moved over or destroyed with the map once nothing names it -- so its destructor may call
 *          `find()` or `put()`; what it puts while the map is cleared or destroyed goes too. A reply that says it
 *          dies quietly (`qb::dedup_reply_dies_quietly`) dies where it stands, for less.
 */
template <class Key, class Resp>
class dedup_map {
    using list_t  = std::list<std::pair<Key, Resp>>; // front = LRU, back = MRU
    using index_t = std::unordered_map<Key, typename list_t::iterator>;

    // Copy-and-swap keeps the destination intact only when the final swaps cannot throw.
    static constexpr bool copy_assign_safe = std::is_nothrow_swappable_v<list_t> && std::is_nothrow_swappable_v<index_t>;
    static constexpr bool dies_quietly     = dedup_reply_dies_quietly<Resp>;

public:
    /** @brief Create a cache holding at most `capacity` entries (clamped to >= 1). */
    explicit dedup_map(std::size_t capacity = 1024)
        : _cap(capacity ? capacity : std::size_t{1}) {}

    dedup_map(const dedup_map &other)
        : _cap(other._cap)
        , _order(other._order) {
        for (auto it = _order.begin(); it != _order.end(); ++it)
            _index.emplace(it->first, it);
    }

    dedup_map &
    operator=(const dedup_map &other)
    requires(copy_assign_safe)
    {
        if (this != &other) {
            dedup_map copy(other);
            swap(copy);
        }
        return *this;
    }

    dedup_map &operator=(const dedup_map &)
    requires(!copy_assign_safe)
    = delete;

    dedup_map(dedup_map &&) = default;

    /// Drop this map's entries (`clear()`), then take `other`'s.
    dedup_map &
    operator=(dedup_map &&other) noexcept(std::is_nothrow_move_assignable_v<list_t> && std::is_nothrow_move_assignable_v<index_t>) {
        if (this != &other) {
            clear();
            _cap   = other._cap;
            _order = std::move(other._order);
            _index = std::move(other._index);
        }
        return *this;
    }

    ~dedup_map() {
        if constexpr (!dies_quietly)
            clear();
    }

    /**
     * @brief Look up `key`; on a hit, promote it to most-recently-used.
     * @return Pointer to the cached response (valid until the next mutating call), or `nullptr`.
     */
    [[nodiscard]] const Resp *
    find(const Key &key) {
        auto it = _index.find(key);
        if (it == _index.end())
            return nullptr;
        _order.splice(_order.end(), _order, it->second); // move node to MRU end
        return std::addressof(it->second->second);
    }

    /**
     * @brief Insert or update `key → value`, evicting the LRU entry if over capacity.
     * @details Whatever throws -- the hash, a copy of the key, a move of the reply, an allocation -- `key` keeps the
     *          reply it had, and the map no more entries than its capacity: one put in a full map may have lost its LRU
     *          entry, as it would have.
     */
    void
    put(const Key &key, Resp value) {
        if (auto it = _index.find(key); it != _index.end()) [[likely]] {
            if constexpr (dies_quietly && std::is_nothrow_move_assignable_v<Resp>) {
                it->second->second = std::move(value);
                _order.splice(_order.end(), _order, it->second);
            } else if constexpr (std::is_nothrow_move_constructible_v<Resp> && std::is_nothrow_move_assignable_v<Resp>) {
                auto const            entry    = it->second;
                [[maybe_unused]] Resp replaced = std::exchange(entry->second, std::move(value)); // dies at the return
                _order.splice(_order.end(), _order, entry);
            } else { // a move or an assignment that throws would leave the entry empty: another takes its place, whole
                list_t other;
                other.emplace_back(key, std::move(value));
                auto const entry = std::exchange(it->second, other.begin());
                _order.splice(_order.end(), other);
                other.splice(other.end(), _order, entry); // dies at the return
            }
            return;
        }
        if (_order.size() >= _cap)
            return put_over_oldest(value, key);
        _order.emplace_back(key, std::move(value));
        unnamed guard{&_order};
        _index.try_emplace(key, std::prev(_order.end()));
        guard.of = nullptr;
    }

    /** @brief True if `key` is cached (does not promote it). Throws what the key's hash or its equality throws. */
    [[nodiscard]] bool
    contains(const Key &key) const {
        return _index.find(key) != _index.end();
    }

    /** @brief Number of cached entries: those a lookup finds, to a value that dies in `clear()` too. */
    [[nodiscard]] std::size_t
    size() const noexcept {
        return _index.size(); // not the list's: where `clear()` lets the entries leave one at a time, it holds unnamed ones
    }

    /** @brief Capacity (max entries before eviction). */
    [[nodiscard]] std::size_t
    capacity() const noexcept {
        return _cap;
    }

    /**
     * @brief Drop all cached entries, and what their values put as they die: the map ends empty.
     * @details Allocates nothing. No entry is in the map any more when the first of them dies: a dying value meets a
     *          whole map, empty but for what the ones before it put, which goes next. Where an empty list allocates
     *          (the MSVC STL), the entries leave one at a time instead, the index first.
     */
    void
    clear() noexcept {
        if constexpr (dies_quietly) {
            _order.clear();
            _index.clear();
        } else if constexpr (std::is_nothrow_default_constructible_v<list_t>) {
            do {
                _index.clear();
                list_t dying;
                dying.swap(_order);
            } while (!_order.empty());
        } else { // an empty list allocates
            _index.clear();
            while (!_order.empty()) {
                if (!_index.empty())
                    std::erase_if(_index, [dying = _order.begin()](auto const &named) { return named.second == dying; });
                _order.pop_front();
            }
        }
    }

private:
    struct unnamed { // the entry put last leaves, unless it got its name
        list_t *of;
        ~unnamed() {
            if (of != nullptr) [[unlikely]]
                of->pop_back();
        }
    };

    /// `put()` of a new key in a full map: the LRU entry's node of the index names the new one, then the LRU entry goes.
    QB_NOINLINE void
    put_over_oldest(Resp &value, const Key &key) {
        list_t aside; // the new entry until it has a name, then the LRU one: what is here at the return dies, the map whole
        aside.emplace_back(key, std::move(value));
        auto node = _index.extract(_order.front().first);
        if (node.empty()) // its key is equal to no key, itself included (a NaN): its name is found by the entry (Huly QB-1390)
            std::erase_if(_index, [oldest = _order.begin()](auto const &named) { return named.second == oldest; });
        try {
            bool named = false;
            if constexpr (std::is_copy_assignable_v<Key>)
                if (!node.empty()) [[likely]] {
                    node.key()    = key;
                    node.mapped() = aside.begin();
                    _index.insert(std::move(node));
                    named = true;
                }
            if (!named)
                _index.insert(typename index_t::value_type(key, aside.begin()));
        } catch (...) {
            aside.splice(aside.end(), _order, _order.begin()); // it has lost its name
            throw;
        }
        _order.splice(_order.end(), aside);
        aside.splice(aside.end(), _order, _order.begin());
    }

    void
    swap(dedup_map &other) {
        using std::swap;
        swap(_cap, other._cap);
        _order.swap(other._order);
        _index.swap(other._index);
    }

    std::size_t _cap;
    list_t      _order;
    index_t     _index;
};

/**
 * @brief Idempotent responder helper — de-duplicates by `e.idempotency_key`, then `answer`s.
 * @ingroup Patterns
 * @tparam E     An `idempotent_event` (a `qb::Request` subtype with an `idempotency_key` field).
 * @tparam Cache A `dedup_map` (or any cache exposing `find(key)->const Resp*` and `put(key, resp)`).
 * @tparam Fn    Callable `Resp(E const&)` computing the response (the side effect) from the request.
 * @param self  The responding actor.
 * @param e     The received request event.
 * @param cache The responder's `dedup_map` keyed by `idempotency_key`.
 * @param fn    Computes the response; **not run again for a key whose response is in `cache`**. It ends neither `e` nor
 *              `cache`, which takes the response once `fn` has returned.
 * @details
 * Call from the responder's `on(E&)`. It (1) consumes live or obsolete responses to `self`'s own asks
 * via `resolve_ask(e)`, (2) for a non-default key already in `cache`, replies the cached response
 * **without** running `fn`, otherwise (3) runs `fn`, caches the result under the key, and replies.
 * A default-valued key (`{}`) bypasses the cache (always runs `fn`) — set a stable key to dedup.
 * @note The promise lasts as long as the response is kept: `fn` runs again for a key evicted since -- give the cache room
 *       for the keys a client may still retry -- and for one whose response was not kept, `fn`, a copy of the response or
 *       the cache having thrown. An effect that must not happen twice records its key with itself, in one transaction.
 * @code
 * struct Charge : qb::Request<Receipt> { std::uint64_t idempotency_key{}; double amount{}; };
 * // responder:
 * qb::dedup_map<std::uint64_t, Receipt> _seen{4096};
 * void on(Charge &c) { qb::answer_idempotent(*this, c, _seen, [&](Charge const &r){ return charge(r); }); }
 * @endcode
 * @see qb::answer, qb::ask_retry, qb::dedup_map
 */
template <idempotent_event E, class Cache, class Fn>
void
answer_idempotent(qb::Actor &self, E &e, Cache &cache, Fn &&fn) {
    if (self.resolve_ask(e))
        return; // own response: delivered to a live operation, or discarded as obsolete.

    using key_t      = std::decay_t<decltype(e.idempotency_key)>;
    const key_t &key = e.idempotency_key;
    if (key != key_t{}) { // a real (non-default) key → eligible for dedup
        if (const auto *cached = cache.find(key)) {
            e.response = *cached; // replay — do NOT re-run the side effect
            self.reply(e);
            return;
        }
        e.response = std::forward<Fn>(fn)(e); // first time for this key
        cache.put(key, e.response);
        self.reply(e);
        return;
    }
    e.response = std::forward<Fn>(fn)(e); // no key → behave like plain answer()
    self.reply(e);
}

} // namespace qb

#endif // QB_CORE_PATTERNS_IDEMPOTENCY_H
