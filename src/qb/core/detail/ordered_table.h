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
#include <type_traits>
#include <utility>
#include <vector>
#include <qb/system/container/unordered_map.h>

namespace qb::detail {

/// The value of an `ordered_table` that holds keys alone.
struct no_value {};

/**
 * @brief Entries in the order they came, each found by its key (Huly QB-1284).
 * @details The keys, and their values beside them, are vectors in insertion order; a hash map holds each live key's
 *          position. A lookup, an insertion and a removal read O(1) expected. A removal destroys the value and leaves
 *          a hole where the entry stood -- the others keep their places, so their order -- and a removed last entry
 *          simply leaves, with the holes before it. Once the holes outnumber the live entries the table is packed:
 *          every live entry moved down in order, its position recorded again. A pack of s slots follows at least
 *          (s + 1) / 2 removals since the last, so a removal pays O(1) amortized, and the vectors hold at most twice
 *          the live entries. `erase_if()` walks every entry once and packs as it goes. A walk (`for_each()`,
 *          `drain()`) visits the live entries in the order they came -- with no hole every slot with no test, else one
 *          test a slot -- and packs nothing.
 *
 *          `Key` is hashed by `std::hash` and compared by `==`; a test instantiates the table with keys that count what
 *          they read. A pack, a removal and `erase_if()` move and look up entries in steps that cannot fail: the
 *          table takes only keys whose moves, hash and `==` do not throw and values whose moves do not, and
 *          `erase_if()` only a predicate that does not.
 */
template <typename Key, typename Value>
requires(std::is_nothrow_move_constructible_v<Key> && std::is_nothrow_move_assignable_v<Key> && std::is_nothrow_move_constructible_v<Value>
         && std::is_nothrow_move_assignable_v<Value> && std::is_nothrow_invocable_v<std::hash<Key> const &, Key const &>
         && noexcept(std::declval<Key const &>() == std::declval<Key const &>()))
class ordered_table {
    std::vector<Key>                    _keys;      ///< insertion order; a hole keeps its slot until a pack
    std::vector<std::optional<Value>>   _values;    ///< beside `_keys`, slot for slot; empty in a hole
    qb::unordered_map<Key, std::size_t> _at;        ///< each live key's slot
    std::size_t                         _holes = 0; ///< the holes among the slots

    // The slots from `n` on dropped (no default construction asked of `Key`).
    void
    shrink(std::size_t const n) noexcept {
        if (_keys.size() > n)
            _keys.erase(_keys.begin() + static_cast<std::ptrdiff_t>(n), _keys.end());
        if (_values.size() > n)
            _values.erase(_values.begin() + static_cast<std::ptrdiff_t>(n), _values.end());
    }

    // The live entries moved down in order over the holes, each one's slot recorded again.
    void
    pack() noexcept {
        std::size_t to = 0;
        for (std::size_t from = 0; from < _keys.size(); ++from) {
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
        _holes = 0;
    }

    // The slot `at`, whose key has left `_at`, leaves the table: a hole, or -- the last slot -- gone, with the
    // holes before it. Packed once the holes outnumber the live entries.
    void
    release(std::size_t const at) noexcept {
        if (at + 1 == _keys.size()) {
            _keys.pop_back();
            _values.pop_back();
            while (!_values.empty() && !_values.back()) {
                _keys.pop_back();
                _values.pop_back();
                --_holes;
            }
        } else {
            _values[at].reset();
            ++_holes;
        }
        if (_holes > _at.size())
            pack();
    }

public:
    ordered_table()                                 = default;
    ordered_table(ordered_table const &)            = default;
    ordered_table &operator=(ordered_table const &) = default;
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
        return _at.size();
    }
    [[nodiscard]] bool
    empty() const noexcept {
        return _at.empty();
    }
    /// The slots held, holes included: at most twice the live entries.
    [[nodiscard]] std::size_t
    slots() const noexcept {
        return _keys.size();
    }
    [[nodiscard]] bool
    contains(Key const &key) const noexcept {
        return _at.find(key) != _at.end();
    }
    /// The value of @p key, or null.
    [[nodiscard]] Value *
    find(Key const &key) noexcept {
        const auto it = _at.find(key);
        return it == _at.end() ? nullptr : std::addressof(*_values[it->second]);
    }
    /// Appends @p key with @p value unless the table holds @p key: false then, and nothing changes.
    bool
    insert(Key const &key, Value value = Value{}) {
        const auto [it, fresh] = _at.try_emplace(key, _keys.size());
        if (!fresh)
            return false;
        try {
            _keys.push_back(key);
            _values.emplace_back(std::move(value));
        } catch (...) {
            shrink(it->second);
            _at.erase(it);
            throw;
        }
        return true;
    }
    /// Appends @p key with @p value, or replaces the value of the entry that holds @p key where it stands.
    void
    insert_or_assign(Key const &key, Value value) {
        if (Value *const held = find(key))
            *held = std::move(value);
        else
            insert(key, std::move(value));
    }
    /// Removes @p key's entry, the others keeping their order. False when the table does not hold @p key.
    bool
    erase(Key const &key) noexcept {
        const auto it = _at.find(key);
        if (it == _at.end())
            return false;
        const std::size_t at = it->second;
        _at.erase(it);
        release(at);
        return true;
    }
    /// Removes every entry for which `pred(key, value)` holds, the others keeping their order: one walk, which packs.
    template <typename Pred>
    requires std::is_nothrow_invocable_r_v<bool, Pred &, Key const &, Value const &>
    std::size_t
    erase_if(Pred &&pred) noexcept {
        std::size_t to = 0, removed = 0;
        for (std::size_t from = 0; from < _keys.size(); ++from) {
            if (!_values[from])
                continue;
            if (pred(static_cast<Key const &>(_keys[from]), static_cast<Value const &>(*_values[from]))) {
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
        _holes = 0;
        return removed;
    }
    /// Visits `f(key, value)` for each live entry, in the order they came: with no hole, every slot, no test; else
    /// one test a slot. The callback changes nothing of the table it walks -- no insert, no erase, no pack: `drain()`
    /// is the walk for a callback that does.
    template <typename F>
    void
    for_each(F &&f) const {
        if (_holes == 0) {
            for (std::size_t i = 0; i < _keys.size(); ++i)
                f(static_cast<Key const &>(_keys[i]), static_cast<Value const &>(*_values[i]));
            return;
        }
        // Both slot arrays stepped together, the key read with its slot: one flag read, one test and one branch a slot
        // more than the dense walk.
        std::optional<Value> const *value = _values.data();
        Key const                  *key   = _keys.data();
        for (std::size_t left = _keys.size(); left != 0; --left, ++key, ++value)
            if (value->has_value()) [[likely]]
                f(*key, static_cast<Value const &>(**value));
    }
    /// Empties the table, then visits `f(key, value)` for each entry it held, in the order they came: the walk for a
    /// callback that changes this table, and the value is the visit's to move from. Every entry is out of the table
    /// while any is visited: not for values whose callbacks or destructors look each other up -- `take_each()` is.
    template <typename F>
    void
    drain(F &&f) {
        ordered_table taken;
        swap(taken);
        for (std::size_t i = 0; i < taken._keys.size(); ++i)
            if (taken._values[i])
                f(static_cast<Key const &>(taken._keys[i]), *taken._values[i]);
    }
    /// Takes the entries out one at a time, in the order they came: each is erased, then handed to `f(key, value)`,
    /// then destroyed, while every entry not yet taken stays in the table, found by its key. What `f` or a destructor
    /// inserts meanwhile is taken too, until the table is empty.
    template <typename F>
    void
    take_each(F &&f) {
        std::vector<Key> keys;
        while (!empty()) {
            keys.clear();
            for_each([&keys](Key const &key, Value const &) { keys.push_back(key); });
            for (Key const &key : keys) {
                Value *const held = find(key);
                if (held == nullptr)
                    continue; // taken by a destructor of one taken before
                Value taken = std::move(*held);
                erase(key);
                f(key, taken);
            }
        }
    }
    void
    swap(ordered_table &other) noexcept {
        _keys.swap(other._keys);
        _values.swap(other._values);
        _at.swap(other._at);
        std::swap(_holes, other._holes);
    }
};

} // namespace qb::detail

#endif // QB_CORE_DETAIL_ORDERED_TABLE_H
