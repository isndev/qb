/**
 * @file qb/core/detail/ordered_table.h
 * @brief Entries kept in the order they came, each found by its key, a removal leaving the others in their order.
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
 * @ingroup Core
 */

#ifndef QB_CORE_DETAIL_ORDERED_TABLE_H
#define QB_CORE_DETAIL_ORDERED_TABLE_H

#include <memory>
#include <cstddef>
#include <optional>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>
#include <qb/system/container/unordered_map.h>
#include <qb/utility/branch_hints.h>

namespace qb::detail {

/// The value of an `ordered_table` that holds keys alone.
struct no_value {};

/**
 * @brief Entries in the order they came, each found by its key (Huly QB-1284).
 * @details The keys, and their values beside them, are vectors in insertion order. Up to `Scanned` of them, a lookup
 *          compares them one after the other, which costs less than a hash; one more, and a hash map holds each live
 *          key's position until the table empties. A lookup, an insertion and a removal read O(1) expected either way.
 *          A removal moves no other entry, so their order stays: the last entry leaves with the empty slots before it,
 *          the first one leaves its slot behind the walks, another a hole between the others. Once the holes outnumber
 *          the live entries the table is packed: every live entry moved down in order, its position recorded again. A
 *          pack of s slots follows at least (s + 1) / 2 removals since the last, so a removal pays O(1) amortized, and
 *          a walk visits at most twice as many slots as entries. The slots left behind are taken back when the table
 *          empties, and by a pack in place of a growth once they are half the vectors. `erase_if()` walks every entry
 *          once and packs as it goes. A walk (`for_each()`, `drain()`) visits the live entries in the order they came --
 *          every slot with no test while none is empty, else one test a slot -- and packs nothing.
 *
 *          For keys the program makes -- ids, tickets --, never for keys a peer chooses: the hash map allocates nothing an
 *          entry, but it doubles while more keys than it probes hash alike.
 *
 *          `Key` is hashed by `std::hash` and compared by `==`; a test instantiates the table with keys that count what
 *          they read. A pack, a removal and `erase_if()` move and look up entries in steps that cannot fail: the
 *          table takes only keys whose moves, hash and `==` do not throw and values whose moves do not, and
 *          `erase_if()` only a predicate that does not. A value leaves the table by a move and dies once the table is
 *          whole again: its destructor may call the table back, and a moved-from value's does nothing. `erase_if()`,
 *          which drops values as it walks, takes only values with no destructor to run.
 */
template <typename Key, typename Value, std::size_t Scanned = 8>
requires(std::is_nothrow_move_constructible_v<Key> && std::is_nothrow_move_assignable_v<Key> && std::is_nothrow_move_constructible_v<Value>
         && std::is_nothrow_move_assignable_v<Value> && std::is_nothrow_invocable_v<std::hash<Key> const &, Key const &>
         && noexcept(std::declval<Key const &>() == std::declval<Key const &>()))
class ordered_table {
    std::vector<Key>                         _keys;      ///< insertion order; a hole keeps its slot until a pack
    std::vector<std::optional<Value>>        _values;    ///< beside `_keys`, slot for slot; empty in a hole
    qb::unordered_flat_map<Key, std::size_t> _at;        ///< each live key's slot; empty while a lookup compares the keys
    std::size_t                              _live  = 0; ///< the entries
    std::size_t                              _first = 0; ///< the first live entry's slot: those before it are left behind
    std::size_t                              _gaps  = 0; ///< the slots that hold no entry: those left behind, and the holes

    static constexpr std::size_t kNowhere = ~std::size_t{0};

    // Whether the hash map holds the entries' slots: always in a table that compares none.
    [[nodiscard]] bool
    indexed() const noexcept {
        return Scanned == 0 || !_at.empty();
    }
    // The slot of `key` in a table with no index, or `kNowhere`.
    [[nodiscard]] std::size_t
    scan(Key const &key) const noexcept {
        for (std::size_t slot = _first; slot < _keys.size(); ++slot)
            if (_keys[slot] == key && _values[slot]) // a hole keeps the key it had
                return slot;
        return kNowhere;
    }
    [[nodiscard]] std::size_t
    slot_of(Key const &key) const noexcept {
        if (!indexed())
            return scan(key);
        if (_live == 0) // always indexed: an empty table hashes nothing
            return kNowhere;
        const auto it = _at.find(key);
        return it == _at.end() ? kNowhere : it->second;
    }

    // Every slot a lookup may compare is taken: the empty ones are taken back or, with none between the entries, the index
    // is made, all of it or nothing.
    QB_NOINLINE void
    outgrow() {
        if (_gaps != 0)
            pack();
        if (_keys.size() < Scanned)
            return;
        try {
            for (std::size_t slot = 0; slot < _keys.size(); ++slot)
                _at.try_emplace(_keys[slot], slot);
        } catch (...) {
            _at.clear();
            throw;
        }
    }

    // The slots from `n` on dropped (no default construction asked of `Key`).
    void
    shrink(std::size_t const n) noexcept {
        if (_keys.size() > n)
            _keys.erase(_keys.begin() + static_cast<std::ptrdiff_t>(n), _keys.end());
        if (_values.size() > n)
            _values.erase(_values.begin() + static_cast<std::ptrdiff_t>(n), _values.end());
    }

    // The live entries moved down in order over the empty slots, each one's slot recorded again.
    void
    pack() noexcept {
        std::size_t to = 0;
        for (std::size_t from = _first; from < _keys.size(); ++from) {
            if (!_values[from])
                continue;
            if (to != from) {
                _keys[to]   = std::move(_keys[from]);
                _values[to] = std::move(_values[from]);
                if (const auto it = _at.find(_keys[to]); it != _at.end())
                    it->second = to;
            }
            ++to;
        }
        shrink(to);
        _first = 0;
        _gaps  = 0;
    }

    // The slot `at`, whose key has left `_at` and whose value has moved out, holds no entry any more. Packed once the
    // holes, the empty slots after the first live entry, outnumber the live entries.
    void
    release(std::size_t const at) noexcept {
        _values[at].reset();
        if (--_live == 0) {
            shrink(0);
            _first = 0;
            _gaps  = 0;
            return;
        }
        ++_gaps;
        if (at == _first) {
            do
                ++_first;
            while (!_values[_first]);
        } else if (at + 1 == _keys.size()) {
            do {
                _keys.pop_back();
                _values.pop_back();
                --_gaps;
            } while (!_values.back());
        }
        if (_gaps - _first > _live)
            pack();
    }

    // A slot of its own at the end for `key`, which the index, if there is one, holds already.
    template <typename... Args>
    QB_GNU_ALWAYS_INLINE void
    push(Key const &key, Args &&...args) {
        if (_keys.size() == _keys.capacity() && _first * 2 >= _keys.size()) [[unlikely]] {
            pack(); // half the slots are left behind: their room taken back rather than more
            if (const auto it = _at.find(key); it != _at.end())
                it->second = _keys.size();
        }
        const std::size_t slot = _keys.size();
        try {
            _keys.push_back(key);
            _values.emplace_back(std::in_place, std::forward<Args>(args)...);
        } catch (...) {
            shrink(slot);
            _at.erase(key);
            throw;
        }
        ++_live;
    }

    // `append()` to a table that must grow, or holds an index. Out of line: the other holds no register for it.
    template <typename... Args>
    QB_NOINLINE void
    append_with_more(Key const &key, Args &&...args) {
        if (!indexed() && slots() == Scanned)
            outgrow();
        if (indexed())
            _at.try_emplace(key, _keys.size());
        push(key, std::forward<Args>(args)...);
    }

    // The walk of a table with empty slots. Out of line: the walk of one without holds no register for it.
    template <typename F>
    QB_NOINLINE void
    for_each_between_gaps(F f) const {
        Key const                  *key   = _keys.data() + _first;
        Key const *const            end   = _keys.data() + _keys.size();
        std::optional<Value> const *value = _values.data() + _first;
        for (; key != end; ++key, ++value)
            if (value->has_value()) [[likely]]
                f(*key, static_cast<Value const &>(**value));
    }

public:
    ordered_table()                      = default;
    ordered_table(ordered_table const &) = default;
    ordered_table &
    operator=(ordered_table const &other) {
        ordered_table copy(other);
        swap(copy);
        return *this;
    }
    /// A table moved from is empty, its count of holes included.
    ordered_table(ordered_table &&other) noexcept {
        swap(other);
    }
    ordered_table &
    operator=(ordered_table &&other) noexcept {
        ordered_table taken(std::move(other));
        swap(taken);
        return *this;
    }
    /// The live entries.
    [[nodiscard]] std::size_t
    size() const noexcept {
        return _live;
    }
    [[nodiscard]] bool
    empty() const noexcept {
        return _live == 0;
    }
    /// The slots a walk visits, the holes included: at most twice the live entries.
    [[nodiscard]] std::size_t
    slots() const noexcept {
        return _keys.size() - _first;
    }
    /// Room for @p n entries: the table grows no more before it holds them.
    void
    reserve(std::size_t const n) {
        _keys.reserve(n);
        _values.reserve(n);
        if (n > Scanned)
            _at.reserve(n);
    }
    [[nodiscard]] bool
    contains(Key const &key) const noexcept {
        return slot_of(key) != kNowhere;
    }
    /// The value of @p key, or null.
    [[nodiscard]] Value *
    find(Key const &key) noexcept {
        const std::size_t slot = slot_of(key);
        return slot == kNowhere ? nullptr : std::addressof(*_values[slot]);
    }
    /// Appends @p key with @p value unless the table holds @p key: false then, and nothing changes.
    bool
    insert(Key const &key, Value value = Value{}) {
        return emplace(key, std::move(value));
    }
    /// `insert()` of a value built from @p args where it stays.
    template <typename... Args>
    bool
    emplace(Key const &key, Args &&...args) {
        if (!indexed()) {
            if (scan(key) != kNowhere)
                return false;
            if (slots() == Scanned) [[unlikely]]
                outgrow();
        }
        if (indexed() && !_at.try_emplace(key, _keys.size()).second)
            return false;
        push(key, std::forward<Args>(args)...);
        return true;
    }
    /// Appends @p key, which the table does not hold: its caller has looked (`contains()`). A table that compares its keys
    /// and has room for one more pays what a vector's `push_back()` does, twice.
    template <typename... Args>
    void
    append(Key const &key, Args &&...args) {
        if constexpr (std::is_nothrow_copy_constructible_v<Key> && std::is_nothrow_constructible_v<Value, Args...>)
            if (const bool compared = _live == 0 ? Scanned != 0 : !indexed() && slots() != Scanned; // an empty table has no index
                compared && _keys.size() != _keys.capacity() && _values.size() != _values.capacity()) [[likely]] {
                _keys.push_back(key);
                _values.emplace_back(std::in_place, std::forward<Args>(args)...);
                ++_live;
                return;
            }
        append_with_more(key, std::forward<Args>(args)...);
    }
    /// Appends @p key with @p value, or replaces the value of the entry that holds @p key where it stands.
    void
    insert_or_assign(Key const &key, Value value) {
        if (Value *const held = find(key))
            std::swap(*held, value); // the old one dies with the parameter
        else
            insert(key, std::move(value));
    }
    /// Removes @p key's entry, the others keeping their order. False when the table does not hold @p key.
    bool
    erase(Key const &key) noexcept {
        if constexpr (std::is_trivially_destructible_v<Value>)
            if (_live == 1 && !indexed()) { // the one entry: compared, and the table is empty
                if (!(_keys[_first] == key))
                    return false;
                _keys.clear();
                _values.clear();
                _live  = 0;
                _first = 0;
                _gaps  = 0;
                return true;
            }
        return take(key).has_value();
    }
    /// `erase()` that hands the value over: empty when the table does not hold @p key.
    [[nodiscard]] std::optional<Value>
    take(Key const &key) noexcept {
        std::optional<Value> taken;
        std::size_t          at;
        if (!indexed()) {
            if (at = scan(key); at == kNowhere)
                return taken;
            taken.emplace(std::move(*_values[at]));
        } else {
            const auto it = _at.find(key);
            if (it == _at.end())
                return taken;
            at = it->second;
            taken.emplace(std::move(*_values[at]));
            _at.erase(it);
        }
        release(at);
        return taken;
    }
    /// Removes every entry for which `pred(key, value)` holds, the others keeping their order: one walk, which packs.
    template <typename Pred>
    requires(std::is_nothrow_invocable_r_v<bool, Pred &, Key const &, Value &> && std::is_trivially_destructible_v<Value>)
    std::size_t
    erase_if(Pred &&pred) noexcept {
        std::size_t to = 0, removed = 0;
        for (std::size_t from = _first; from < _keys.size(); ++from) {
            if (!_values[from])
                continue;
            if (pred(static_cast<Key const &>(_keys[from]), *_values[from])) {
                _at.erase(_keys[from]);
                ++removed;
                continue;
            }
            if (to != from) {
                _keys[to]   = std::move(_keys[from]);
                _values[to] = std::move(_values[from]);
                if (const auto it = _at.find(_keys[to]); it != _at.end())
                    it->second = to;
            }
            ++to;
        }
        shrink(to);
        _live  = to;
        _first = 0;
        _gaps  = 0;
        return removed;
    }
    /// Whether every slot holds an entry.
    [[nodiscard]] bool
    packed() const noexcept {
        return _gaps == 0;
    }
    /// Every slot made to hold an entry now, not once the holes outnumber the entries: O(slots) when one holds none.
    void
    close_ranks() noexcept {
        if (_gaps != 0)
            pack();
    }
    /// Visits `f(key, value)` for each live entry, in the order they came: while no slot is empty, every slot, no test;
    /// else one test a slot. The callback changes nothing of the table it walks -- no insert, no erase, no pack:
    /// `drain()` is the walk for a callback that does.
    template <typename F>
    void
    for_each(F f) const {
        if (_gaps != 0) [[unlikely]]
            return for_each_between_gaps(std::move(f));
        for_each_packed(std::move(f));
    }
    /// `for_each()` of a table the caller knows is `packed()`: it asks nothing.
    template <typename F>
    void
    for_each_packed(F f) const {
        // Both slot arrays stepped together from pointers read once: the callback moves neither.
        Key const                  *key   = _keys.data();
        Key const *const            end   = key + _keys.size();
        std::optional<Value> const *value = _values.data();
        for (; key != end; ++key, ++value)
            f(*key, static_cast<Value const &>(**value));
    }
    /// The keys of a table the caller knows is `packed()`, in the order they came: the table's own array, for a caller
    /// that walks them itself. The array stays where it is while the table neither grows nor packs, and a move of the
    /// table takes it as it is: the keys are read there after a move too.
    [[nodiscard]] std::span<Key const>
    packed_keys() const noexcept {
        return {_keys.data(), _keys.size()};
    }
    /// Empties the table, then visits `f(key, value)` for each entry it held, in the order they came: the walk for a
    /// callback that changes this table, and the value is the visit's to move from. Every entry is out of the table
    /// while any is visited: not for values whose callbacks or destructors look each other up -- `take_each()` is.
    template <typename F>
    void
    drain(F &&f) {
        ordered_table taken;
        swap(taken);
        for (std::size_t i = taken._first; i < taken._keys.size(); ++i)
            if (taken._values[i])
                f(static_cast<Key const &>(taken._keys[i]), *taken._values[i]);
    }
    /// Takes the entries out one at a time, in the order they came: each is erased, then handed to `f(key, value)`,
    /// then destroyed, while every entry not yet taken stays in the table, found by its key. What `f` or a destructor
    /// inserts meanwhile is taken too, until the table is empty.
    template <typename F>
    void
    take_each(F &&f) {
        while (!empty()) {
            const Key key   = _keys[_first]; // take can pack the table, and the visitor can change it
            auto      taken = take(key);
            f(key, *taken);
        }
    }
    void
    swap(ordered_table &other) noexcept {
        _keys.swap(other._keys);
        _values.swap(other._values);
        _at.swap(other._at);
        std::swap(_live, other._live);
        std::swap(_first, other._first);
        std::swap(_gaps, other._gaps);
    }
};

} // namespace qb::detail

#endif // QB_CORE_DETAIL_ORDERED_TABLE_H
