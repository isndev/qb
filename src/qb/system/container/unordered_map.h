/**
 * @file qb/system/container/unordered_map.h
 * @brief Optimized unordered map implementations
 *
 * This file provides optimized and specialized unordered map implementations
 * for the QB framework. It includes high-performance alternatives to the
 * standard unordered_map using flat hash maps from the ska_hash library,
 * and case-insensitive string map implementations.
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
 * @ingroup Container
 */

#ifndef QB_UNORDERED_MAP_H
#define QB_UNORDERED_MAP_H
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
// g++ 16 (16.2.0, not g++ 14) reads ska's clear(), inlined into the destructor of a table that a std::optional held,
// reset and emplaced again across a loop and a catch, as reading a member never written: the optional's state hides
// that a reset one holds no table. Here, at the including site, and for a consumer's own unit too, which meets it
// with qb's headers as SYSTEM; unordered_set.h includes ska the same way (Huly QB-1284).
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
#include <qb/vendor/ska_hash/unordered_map.hpp>
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace qb {

/**
 * @brief A high-performance flat hash map implementation
 *
 * This is a type alias for ska::flat_hash_map which provides better performance
 * characteristics than std::unordered_map for many use cases (open addressing, robin hood hashing). A value's
 * destructor must not reach the map: an erase, clear() or ~map() destroys it in a slot still counted (Huly QB-1284).
 *
 * @tparam K The key type
 * @tparam V The value type
 * @tparam H The hash function type (defaults to std::hash<K>)
 * @tparam E The equality function type (defaults to std::equal_to<K>)
 * @tparam A The allocator type
 */
template <typename K, typename V, typename H = std::hash<K>, typename E = std::equal_to<K>, typename A = std::allocator<std::pair<const K, V>>>
using unordered_flat_map = ska::flat_hash_map<K, V, H, E, A>;

/**
 * @brief The primary unordered map implementation
 *
 * A node-based hash map with a chained bucket array: the value lives in an
 * individually allocated `sherwood_v10_entry`, so references and pointers to
 * elements survive a rehash (only iterators are invalidated) — the same
 * stability contract `std::unordered_map` offers, with better locality on the
 * bucket walk. qb relies on that: `VirtualCore::ActorMap`, `Main::_registered_services`
 * and `router::memh::_registered_events` are all held across insertions.
 *
 * @warning **This alias is unconditional, and must stay that way.** Until 3.0.0 it
 *          resolved to `ska::unordered_map` under `NDEBUG` and to `std::unordered_map`
 *          otherwise (added 2020-03-30 in e88a597c, with no recorded rationale beyond
 *          "better debugging support" — i.e. debugger pretty-printers). That made the
 *          *identity and layout* of a public type depend on a build macro:
 *          `sizeof(qb::unordered_map<int,int>)` was 32 with `NDEBUG` and 40 without,
 *          and the type is a data member of public classes (`qb::VirtualCore`,
 *          `qb::Main`, `qb::router::*`) and of qbm's public headers. A consumer
 *          compiled without `NDEBUG` — `CMAKE_BUILD_TYPE=Debug`, or simply *unset*,
 *          which is the default — against a Release-built libqb therefore read a
 *          `ska` map through `std` layout and aborted at runtime
 *          (`std::overflow_error: __next_prime overflow`).
 *
 *          A public type must not change identity with a build macro. Debug-time
 *          diagnostics are a separate, opt-in concern and must not alter the public
 *          type; nothing in qb consumed the `std::` branch other than the debugger.
 *          `qbmModuleConfig.cmake.in` carries the matching configure-time tripwire
 *          (`QB_ABI_UNORDERED_MAP`) so a future reintroduction fails loudly at
 *          `find_package()` time instead of at runtime.
 *
 * @note **`contains()` is a qb addition to the fork.** Upstream `ska::unordered_map`
 *       predates C++20 and has no such member, which made this the one place the drop-in
 *       promise above failed — a caller reaching for the obvious spelling got a compile
 *       error naming a template deep inside the vendored header. `qb/vendor/ska_hash/` is
 *       a qb fork, not a verbatim copy (it already carries a local fix for a shared empty
 *       sentinel), and the vendor-attribution contract requires the license to be present,
 *       installable and recorded — not the source to be untouched — so the member was
 *       added rather than documented away. It is scoped exactly like `count()`: same key
 *       type, same lookup, same O(1), and **no heterogeneous overload**, because `find()`
 *       has none either and adding one would out-promise the container.
 *
 * @tparam K The key type
 * @tparam V The value type
 * @tparam H The hash function type (defaults to std::hash<K>)
 * @tparam E The equality function type (defaults to std::equal_to<K>)
 * @tparam A The allocator type
 * @ingroup Container
 */
template <typename K, typename V, typename H = std::hash<K>, typename E = std::equal_to<K>, typename A = std::allocator<std::pair<const K, V>>>
using unordered_map = ska::unordered_map<K, V, H, E, A>;

namespace detail {
/**
 * @brief Lowercase one ASCII character at compile time.
 * @param c The character to convert.
 * @return The lowercase character, or the original byte outside 'A' through 'Z'.
 */
constexpr char
icase_lower_byte(const char c) {
    return (c >= 'A' && c <= 'Z') ? c + ('a' - 'A') : c;
}

/// Eight bytes with every `'A'`..`'Z'` lowercased and every other byte left alone.
[[nodiscard]] constexpr std::uint64_t
icase_lower_word(std::uint64_t w) noexcept {
    constexpr std::uint64_t ones = 0x0101010101010101ULL;
    // Bit 7 is cleared first so the two additions never carry into the next byte; a byte
    // that had it set is not an ASCII letter and is excluded by `~w` below.
    const std::uint64_t lo       = w & (ones * 0x7F);
    const std::uint64_t ge_a     = lo + ones * (0x80 - 'A');     // bit 7 set iff byte >= 'A'
    const std::uint64_t gt_z     = lo + ones * (0x80 - 'Z' - 1); // bit 7 set iff byte > 'Z'
    const std::uint64_t is_upper = ge_a & ~gt_z & ~w & (ones * 0x80);
    return w | (is_upper >> 2); // 0x80 >> 2 == 0x20: the case bit
}

/**
 * @brief Lowercase ASCII in the buffer the map is about to move.
 *
 * Below eight bytes, store just the changed bytes. Otherwise skip unchanged words and store
 * each changed eight-byte word in full. The last word can overlap the preceding one.
 * An already lowercase query parameter or HTTP/2 header needs no stores. That matters for
 * a short string because the move loads the whole string object. Narrower stores into its
 * inline buffer cannot be forwarded to that load: it waits until the store buffer drains (Huly QB-1248).
 *
 * @param text The bytes to fold in place.
 * @param n    The number of bytes.
 */
inline void
icase_lower_in_place(char *text, std::size_t n) noexcept {
    if (n < sizeof(std::uint64_t)) {
        for (std::size_t i = 0; i < n; ++i) {
            const char c = text[i];
            if (const char folded = icase_lower_byte(c); folded != c)
                text[i] = folded;
        }
        return;
    }
    std::size_t i = 0;
    for (; i + sizeof(std::uint64_t) <= n; i += sizeof(std::uint64_t)) {
        std::uint64_t w;
        std::memcpy(&w, text + i, sizeof w);
        if (const std::uint64_t folded = icase_lower_word(w); folded != w)
            std::memcpy(text + i, &folded, sizeof folded);
    }
    if (i < n) {
        std::uint64_t w;
        std::memcpy(&w, text + n - sizeof w, sizeof w);
        if (const std::uint64_t folded = icase_lower_word(w); folded != w)
            std::memcpy(text + n - sizeof folded, &folded, sizeof folded);
    }
}

} // namespace detail

/**
 * @brief ASCII case folding for the case-insensitive maps.
 *
 * `fold()` lowercases bytes in place or into a caller's buffer, eight at a time.
 * Each `convert()` overload returns an independent string, even for an rvalue.
 * This keeps the 3.3.0 overload set for traits that import it with `using`.
 * On insertion the default map can instead fold a surrendered string in place
 * and move its buffer into storage (Huly QB-1216, QB-1248).
 */
class string_to_lower {
public:
    /**
     * @brief Lowercases `n` bytes of `src` into `dst`, ASCII only (`'A'`..`'Z'`; every other byte is copied unchanged).
     *
     * Eight bytes per step, the last eight re-read overlapped (folding is idempotent), a byte
     * loop under eight. `dst` may be `src` itself (in place) or a non-overlapping buffer.
     *
     * @param src The bytes to fold.
     * @param dst Where the folded bytes go; at least `n` bytes.
     * @param n   How many bytes.
     */
    static void
    fold(const char *src, char *dst, std::size_t n) noexcept {
        if (n < sizeof(std::uint64_t)) {
            for (std::size_t i = 0; i < n; ++i)
                dst[i] = detail::icase_lower_byte(src[i]);
            return;
        }
        std::size_t i = 0;
        for (; i + sizeof(std::uint64_t) <= n; i += sizeof(std::uint64_t)) {
            std::uint64_t w;
            std::memcpy(&w, src + i, sizeof w);
            w = detail::icase_lower_word(w);
            std::memcpy(dst + i, &w, sizeof w);
        }
        if (i < n) {
            std::uint64_t w;
            std::memcpy(&w, src + n - sizeof w, sizeof w);
            w = detail::icase_lower_word(w);
            std::memcpy(dst + n - sizeof w, &w, sizeof w);
        }
    }

    /**
     * @brief Converts a character array to lowercase
     *
     * @tparam N Size of the character array; `N - 1` bytes are converted (a string literal).
     * @param str The input character array
     * @return std::string Lowercase version of the input string
     */
    template <std::size_t N>
    static std::string
    convert(const char (&str)[N]) {
        std::string copy(str, N - 1);
        fold(copy.data(), copy.data(), N - 1);
        return copy;
    }

    /**
     * @brief Converts a string to lowercase
     *
     * @param str The input string
     * @return std::string Lowercase version of the input string
     */
    [[nodiscard]] static std::string
    convert(std::string const &str) {
        std::string copy(str);
        fold(copy.data(), copy.data(), copy.size());
        return copy;
    }

    /**
     * @brief Converts a string_view to lowercase
     *
     * @param str The input string_view
     * @return std::string Lowercase version of the input string
     */
    [[nodiscard]] static std::string
    convert(std::string_view const &str) {
        std::string copy(str);
        fold(copy.data(), copy.data(), copy.size());
        return copy;
    }
};

/**
 * @brief The transparent string hash the case-insensitive maps key on
 *
 * Hashes any string-like key through `std::hash<std::string_view>`, whose value the standard
 * requires to equal `std::hash<std::string>` of the same bytes ([basic.string.hash]): a map that
 * switches to it keeps every bucket, and every iteration order, it had with `std::hash<std::string>`,
 * and gains lookups that take a `std::string_view` without building a `std::string` first.
 */
struct string_hash {
    using is_transparent = void;

    [[nodiscard]] std::size_t
    operator()(std::string_view key) const noexcept {
        return std::hash<std::string_view>{}(key);
    }
};

/// Specialize for the unqualified trait before first use. Both shortcuts, if present,
/// must agree with convert. A specialization never opts a derived type in.
template <typename Trait>
inline constexpr bool icase_trait_owns_folds = false;

template <>
inline constexpr bool icase_trait_owns_folds<string_to_lower> = true;

namespace detail {

template <typename Trait>
inline constexpr bool icase_opted_in = icase_trait_owns_folds<std::remove_cv_t<Trait>>;

template <typename Trait>
concept icase_legacy = requires { sizeof(Trait); } && !std::is_base_of_v<string_to_lower, Trait> && !icase_opted_in<Trait>;

template <typename Trait, typename Key>
concept icase_in_place = std::is_same_v<Key, std::string> && icase_opted_in<Trait>
                         && (std::is_same_v<std::remove_cv_t<Trait>, string_to_lower>
                             || requires(std::string &key) { static_cast<void>(Trait::fold_in_place(key.data(), key.size())); });

template <typename Trait>
[[nodiscard]] std::string &&
icase_fold_string(std::string &key) {
    if constexpr (std::is_same_v<std::remove_cv_t<Trait>, string_to_lower>)
        icase_lower_in_place(key.data(), key.size());
    else
        static_cast<void>(Trait::fold_in_place(key.data(), key.size()));
    return std::move(key);
}

template <typename T>
inline constexpr bool icase_array =
    std::is_bounded_array_v<std::remove_reference_t<T>> && std::is_same_v<std::remove_extent_t<std::remove_cvref_t<T>>, char>;

} // namespace detail

/**
 * @brief A case-insensitive map storing the spelling chosen by the trait.
 *
 * The stored key is built on insertion (`emplace`, `try_emplace`, `operator[]`). Normally
 * `_Trait::convert` builds it, even for a duplicate. The converter determines the state of
 * the caller's argument. The default map instead folds a non-const `std::string` rvalue
 * where the caller holds it and moves it on insertion, saving a second allocation for a
 * long key (Huly QB-1216). An already lowercase key needs no stores during this fold
 * (Huly QB-1248). An opted-in trait can supply its own `fold_in_place(char *, std::size_t)`.
 *
 * On this in-place path a duplicate leaves the caller's string folded and unmoved for
 * `try_emplace` and `operator[]`. Duplicate `emplace` follows the base map's rules.
 * `qb::unordered_map` only reads the folded argument. Keep a separate copy if a mapped
 * argument needs the original spelling.
 *
 * With view lookup and an eligible `fold()`, a lookup (`find`, `at`, `has`, `erase(key)`)
 * folds a viewable key of up to `lookup_fold_capacity` bytes inclusive into a stack buffer.
 * Longer keys go to `convert` as a named const view. A derivative without opt-in uses
 * that view at every length where 3.3.0 selects this path. Other converting lookups
 * forward the caller's key, so a custom converter can consume an rvalue.
 *
 * Insertion and `convert_key` pass a `char` array to the trait as written.
 * `string_to_lower` reads N - 1 bytes, as does lookup through a view. With any other
 * trait, pass a key containing a zero byte as a `std::string_view` with its length.
 * With the default overloads, wrap a C string pointer in a view except for `find`,
 * `has` and `at`.
 *
 * @tparam _Map The underlying map type.
 * @tparam _Trait The string conversion trait (defaults to string_to_lower). Its shortcuts
 *         must agree with `convert()`. A derivative of `string_to_lower` uses conversion
 *         on every path so an inherited fold cannot miss its keys (Huly QB-1284).
 *         To restore matching shortcuts, specialize for the unqualified type before first use with
 *         `template <> inline constexpr bool qb::icase_trait_owns_folds<MyTrait> = true;`
 *         Independent traits keep the 3.3.0 buffer fold and need opt-in only for in-place insertion.
 */
template <typename _Map, typename _Trait = string_to_lower>
class icase_basic_map : _Map {
    using base_t = _Map;

    /// The stack buffer a lookup key is folded into. Longer keys are converted instead.
    static constexpr std::size_t inline_fold_capacity = 128;

    /// A transparent hash and equality, or comparator, let the base look up a view directly.
    static constexpr bool heterogeneous_lookup = requires(const base_t &m, std::string_view v) { m.find(v); };

    // Keep the 3.3.0 capacity probe in the map's access context. Only an actual
    // view lookup needs overload resolution on the array and two prvalues.
    static constexpr bool trait_folds = requires(const char *s, char *d, std::size_t n) {
        requires detail::icase_opted_in<_Trait> || detail::icase_legacy<_Trait>;
        _Trait::fold(s, d, n);
    };

    /// The bytes of a key, as a view: `N - 1` for a character array (a string literal), `std::string_view` for anything that converts to one.
    template <std::size_t N>
    [[nodiscard]] static constexpr std::string_view
    key_view(const char (&key)[N]) noexcept {
        return {key, N - 1};
    }
    template <typename T>
    requires(!std::is_array_v<std::remove_cvref_t<T>> && std::is_convertible_v<const T &, std::string_view>)
    [[nodiscard]] static constexpr std::string_view
    key_view(const T &key) noexcept(std::is_nothrow_convertible_v<const T &, std::string_view>) {
        return std::string_view{key};
    }

    /// Whether a key of type `T` can take the stack-folded path.
    template <typename T>
    static constexpr bool viewable_key = requires(const T &key) { key_view(key); };

    template <typename T, typename Op>
    static decltype(auto)
    with_folded_key(T &&key, Op &&op) {
        // A disabled fold still determines which converter 3.3.0 chose. A hidden
        // or deleted fold can leave even a derivative on the forwarding path.
        constexpr bool use_view = requires(const char *s, char *d, std::size_t n) {
            requires heterogeneous_lookup && viewable_key<std::remove_cvref_t<T>>;
            _Trait::fold(s, d, n);
        };
        if constexpr (use_view) {
            const std::string_view raw = key_view(key);
            if constexpr (requires(char (&folded)[inline_fold_capacity]) {
                              requires trait_folds;
                              static_cast<void>(_Trait::fold(raw.data(), folded, raw.size()));
                          }) {
                if (raw.size() <= inline_fold_capacity) {
                    char folded[inline_fold_capacity];
                    static_cast<void>(_Trait::fold(raw.data(), folded, raw.size()));
                    return op(std::string_view{folded, raw.size()});
                }
            }
            if constexpr (requires { _Trait::convert(raw); })
                return op(_Trait::convert(raw));
            else
                return op(_Trait::convert(std::forward<T>(key)));
        } else if constexpr (requires { _Trait::convert(std::forward<T>(key)); }) {
            return op(_Trait::convert(std::forward<T>(key)));
        } else {
            // In particular a C pointer can tie the string and view overloads.
            const std::string_view raw = key_view(key);
            return op(_Trait::convert(raw));
        }
    }

public:
    /** @brief Default constructor */
    icase_basic_map() = default;

    /** @brief Copy constructor */
    icase_basic_map(icase_basic_map const &) = default;

    /** @brief Move constructor: as nothrow as the base map's own -- MSVC's `std::map` allocates its sentinel in its
     *         move constructor, and a move that cannot throw would terminate on a full heap (Huly QB-1074). */
    icase_basic_map(icase_basic_map &&) noexcept(std::is_nothrow_move_constructible_v<_Map>) = default;

    /**
     * @brief Initializer list constructor
     *
     * @param il Initializer list of key-value pairs
     */
    icase_basic_map(std::initializer_list<typename _Map::value_type> il) {
        for (auto &it : il)
            emplace(it.first, std::move(it.second));
    }

    /** @brief Copy assignment operator */
    icase_basic_map &operator=(icase_basic_map const &) = default;

    /** @brief Move assignment operator: as nothrow as the base map's own (Huly QB-1074). */
    icase_basic_map &operator=(icase_basic_map &&) noexcept(std::is_nothrow_move_assignable_v<_Map>) = default;

    /**
     * @brief Emplace a new key-value pair using the canonical key
     *
     * @tparam T Key type
     * @tparam _Args Value constructor argument types
     * @param key The key to convert, or a non-const string rvalue to fold in place on the
     *            default or opted-in path. See the class contract for duplicates.
     * @param args Arguments to construct the value
     * @return Result of the underlying map's emplace operation
     */
    template <typename T, typename... _Args>
    auto
    emplace(T &&key, _Args &&...args) {
        auto &base = static_cast<base_t &>(*this);
        if constexpr (detail::icase_in_place<_Trait, T>)
            return base.emplace(detail::icase_fold_string<_Trait>(key), std::forward<_Args>(args)...);
        else if constexpr (std::is_same_v<std::remove_cv_t<_Trait>, string_to_lower>
                           || (detail::icase_array<T> && !requires { _Trait::convert(std::forward<T>(key)); }))
            return base.emplace(convert_key(std::forward<T>(key)), std::forward<_Args>(args)...);
        else
            return base.emplace(_Trait::convert(std::forward<T>(key)), std::forward<_Args>(args)...);
    }

    /**
     * @brief Try to emplace a new key-value pair using the canonical key
     *
     * @tparam T Key type
     * @tparam _Args Value constructor argument types
     * @param key The key to convert, or a non-const string rvalue to fold in place on the
     *            default or opted-in path. See the class contract for duplicates.
     * @param args Arguments to construct the value
     * @return Result of the underlying map's try_emplace operation
     */
    template <typename T, typename... _Args>
    auto
    try_emplace(T &&key, _Args &&...args) {
        auto &base = static_cast<base_t &>(*this);
        if constexpr (detail::icase_in_place<_Trait, T>)
            return base.try_emplace(detail::icase_fold_string<_Trait>(key), std::forward<_Args>(args)...);
        else if constexpr (std::is_same_v<std::remove_cv_t<_Trait>, string_to_lower>
                           || (detail::icase_array<T> && !requires { _Trait::convert(std::forward<T>(key)); }))
            return base.try_emplace(convert_key(std::forward<T>(key)), std::forward<_Args>(args)...);
        else
            return base.try_emplace(_Trait::convert(std::forward<T>(key)), std::forward<_Args>(args)...);
    }

    /**
     * @brief Access a value by key, using the canonical key
     *
     * @tparam T Key type
     * @param key The key to normalize for lookup.
     * @return Reference to the value associated with the key
     * @throws std::out_of_range if the key is not found
     */
    template <typename T>
    [[nodiscard]] auto &
    at(T &&key) {
        auto it = find(std::forward<T>(key));
        if (it == static_cast<base_t &>(*this).end())
            throw std::out_of_range("Argument passed to at() was not in the map.");
        return it->second;
    }

    /**
     * @brief Access a value by key, using the canonical key (const version)
     *
     * @tparam T Key type
     * @param key The key to normalize for lookup.
     * @return Reference to the value associated with the key
     * @throws std::out_of_range if the key is not found
     */
    template <typename T>
    [[nodiscard]] const auto &
    at(T &&key) const {
        auto it = find(std::forward<T>(key));
        if (it == static_cast<base_t const &>(*this).end())
            throw std::out_of_range("Argument passed to at() was not in the map.");
        return it->second;
    }

    /**
     * @brief Access or insert a value by key, using the canonical key
     *
     * @tparam T Key type
     * @param key The key to convert, or a non-const string rvalue to fold in place on the
     *            default or opted-in path. See the class contract for duplicates.
     * @return Reference to the value associated with the key
     */
    template <typename T>
    auto &
    operator[](T &&key) {
        auto &base = static_cast<base_t &>(*this);
        if constexpr (detail::icase_in_place<_Trait, T>)
            return base[detail::icase_fold_string<_Trait>(key)];
        else if constexpr (std::is_same_v<std::remove_cv_t<_Trait>, string_to_lower>
                           || (detail::icase_array<T> && !requires { _Trait::convert(std::forward<T>(key)); }))
            return base[convert_key(std::forward<T>(key))];
        else
            return base[_Trait::convert(std::forward<T>(key))];
    }

    /**
     * @brief Find a key-value pair by key, using the canonical key
     *
     * @tparam T Key type
     * @param key The key to normalize for lookup.
     * @return Iterator to the key-value pair if found, or end() if not found
     */
    template <typename T>
    [[nodiscard]] auto
    find(T &&key) {
        return with_folded_key(std::forward<T>(key), [this](auto const &folded) { return static_cast<base_t &>(*this).find(folded); });
    }

    /**
     * @brief Find a key-value pair by key, using the canonical key (const
     * version)
     *
     * @tparam T Key type
     * @param key The key to normalize for lookup.
     * @return Iterator to the key-value pair if found, or end() if not found
     */
    template <typename T>
    [[nodiscard]] auto
    find(T &&key) const {
        return with_folded_key(std::forward<T>(key), [this](auto const &folded) { return static_cast<base_t const &>(*this).find(folded); });
    }

    /**
     * @brief Check if a key exists in the map
     *
     * @tparam T Key type
     * @param key The key to normalize for lookup.
     * @return true if the key exists, false otherwise
     */
    template <typename T>
    [[nodiscard]] bool
    has(T &&key) const {
        return find(std::forward<T>(key)) != this->cend();
    }

    /**
     * @brief Erase a key-value pair by key, using the canonical key
     *
     * Every key form is folded, a `const std::string &` included. The base's own
     * `erase(const key_type &)` is deliberately not exposed: for a `const std::string` lvalue
     * it ties with this template, wins as the non-template, and looks the UNFOLDED key up in
     * folded storage (Huly QB-279). Use a const_iterator for position erase
     * when the trait can also convert a mutable iterator as a key.
     *
     * @tparam T Key type
     * @param key The key to normalize for lookup.
     * @return The number of elements erased.
     */
    template <typename T>
    requires requires(T &&key) { _Trait::convert(std::forward<T>(key)); }
             || (detail::icase_array<T> && !std::is_convertible_v<T &&, typename base_t::const_iterator>
                 && requires(const std::string_view raw) { _Trait::convert(raw); })
    std::size_t
    erase(T &&key) {
        return with_folded_key(std::forward<T>(key), [this](auto const &folded) -> std::size_t {
            auto      &base = static_cast<base_t &>(*this);
            const auto it   = base.find(folded);
            if (it == base.end())
                return 0;
            base.erase(it);
            return 1;
        });
    }

    /**
     * @brief Erase the element at a position (an `iterator` converts)
     * @param pos A valid, dereferenceable position of this map.
     * @return What the base map's position `erase` returns.
     */
    auto
    erase(typename base_t::const_iterator pos) {
        return static_cast<base_t &>(*this).erase(pos);
    }

    /**
     * @brief Erase the elements of the range [first, last)
     * @param first The first position to erase.
     * @param last The position after the last one to erase.
     * @return What the base map's range `erase` returns.
     */
    auto
    erase(typename base_t::const_iterator first, typename base_t::const_iterator last) {
        return static_cast<base_t &>(*this).erase(first, last);
    }

    // Import methods from the base map (`erase` is spelled out above, never imported)
    using base_t::begin;
    using base_t::cbegin;
    using base_t::cend;
    using base_t::clear;
    using base_t::empty;
    using base_t::end;
    using base_t::size;

    /**
     * @brief Convert a key to its canonical spelling
     *
     * Utility method to normalize a key outside of map operations.
     *
     * @tparam T Key type
     * @param key The key to convert
     * @return std::string The normalized key
     * @throws std::bad_alloc (or whatever `_Trait::convert` throws) when the folded `std::string` cannot be
     *         allocated. Not `noexcept`: it was until 3.3, which turned that failure into `std::terminate()` (Huly
     *         QB-1074). See `lookup_fold_capacity` for the stack path.
     */
    template <typename T>
    static std::string
    convert_key(T &&key) {
        if constexpr (detail::icase_array<T> && !requires { _Trait::convert(std::forward<T>(key)); }) {
            // Competing string and view conversions can make the array call ambiguous.
            const std::string_view raw = key_view(key);
            return _Trait::convert(raw);
        } else {
            return _Trait::convert(std::forward<T>(key));
        }
    }

    /// Inclusive byte bound for viewable keys. Zero disables the stack path, even for an empty key.
    /// As in 3.3.0, capacity tests fold with named pointers and size. If the actual buffer
    /// call is ill-formed, lookup can still use conversion.
    /// The buffer needs no allocation. Key adaptation, trait and base operations must also be
    /// allocation-free, and a missing at() can allocate its exception. Longer keys use conversion.
    static constexpr std::size_t lookup_fold_capacity = heterogeneous_lookup && trait_folds ? inline_fold_capacity : 0;
};

/**
 * @brief Case-insensitive ordered map using std::map
 *
 * The comparator is transparent (`std::less<>`), so a lookup takes its folded key as a view.
 *
 * @tparam Value The value type
 * @tparam _Trait The trait class for string conversion (defaults to string_to_lower)
 */
template <typename Value, typename _Trait = string_to_lower>
using icase_map = icase_basic_map<std::map<std::string, Value, std::less<>>, _Trait>;

/**
 * @brief Case-insensitive unordered map using qb::unordered_map
 *
 * Keyed on `qb::string_hash` and `std::equal_to<>`, both transparent, so a lookup takes its
 * folded key as a view; the hash values are those of `std::hash<std::string>`.
 *
 * @tparam Value The value type
 * @tparam _Trait The trait class for string conversion (defaults to string_to_lower)
 */
template <typename Value, typename _Trait = string_to_lower>
using icase_unordered_map = icase_basic_map<qb::unordered_map<std::string, Value, string_hash, std::equal_to<>>, _Trait>;

} // namespace qb

#endif // QB_UNORDERED_MAP_H
