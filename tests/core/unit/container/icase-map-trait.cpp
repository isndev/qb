/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/container/icase-map-trait.cpp
 * @brief A case-insensitive map folds a key one way on every public path, whatever its trait derives from (Huly QB-1284).
 *
 * Cross 19 ways to put a key with 64 ways to reach it, for both aliases and two lengths.
 * In 3.3.0 a derived converter can disagree with the inherited lookup fold on short keys.
 * A fold agrees with the convert() it was written beside: a trait that keeps its base's fold() and redeclares
 * convert() is converted on every path. Every other trait keeps the release buffer fold, and one that names itself
 * (`folds_as`) gives its fold_in_place() too. Counters distinguish the paths.
 */

#include <cstddef>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <qb/system/container/unordered_map.h>

namespace icase_map_trait_test {

// --- the keys --------------------------------------------------------------------------------------------------------

constexpr char
upper_of(char c) noexcept {
    return (c >= 'a' && c <= 'z') ? static_cast<char>(c - ('a' - 'A')) : c;
}

constexpr char
lower_of(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

std::string
upper_cased(std::string text) {
    for (char &c : text)
        c = upper_of(c);
    return text;
}

std::string
lower_cased(std::string text) {
    for (char &c : text)
        c = lower_of(c);
    return text;
}

/// One key in two spellings, each a character array so that the literal form exists at any length: the one put in, and
/// the same bytes with the case of every letter swapped, the one looked up.
template <std::size_t N>
struct spellings {
    char put[N + 1];
    char look[N + 1];
};

/// `head`, then letters of alternating case up to `N` bytes.
template <std::size_t N>
constexpr spellings<N>
spell(std::string_view head) noexcept {
    spellings<N> out{};
    for (std::size_t i = 0; i < N; ++i) {
        const char c = i < head.size() ? head[i] : static_cast<char>((i % 2 == 0 ? 'A' : 'a') + static_cast<int>(i % 26));
        out.put[i]   = c;
        out.look[i]  = c == upper_of(c) ? lower_of(c) : upper_of(c);
    }
    return out;
}

inline constexpr spellings<12>  short_spellings = spell<12>("Content-Type");
inline constexpr spellings<200> long_spellings  = spell<200>("X-Long-Header-");

static_assert(std::string_view(short_spellings.put) == "Content-Type" && std::string_view(short_spellings.look) == "cONTENT-tYPE");
static_assert(std::string_view(long_spellings.put).size() == 200 && std::string_view(long_spellings.look).size() == 200);

/// 12 bytes: within the 128 a lookup folds on the stack.
struct short_key {
    static constexpr const char *name = "12-byte key";

    static constexpr auto &
    put() noexcept {
        return short_spellings.put;
    }
    static constexpr auto &
    look() noexcept {
        return short_spellings.look;
    }
};

/// 200 bytes: past them, where a lookup converts whatever the trait.
struct long_key {
    static constexpr const char *name = "200-byte key";

    static constexpr auto &
    put() noexcept {
        return long_spellings.put;
    }
    static constexpr auto &
    look() noexcept {
        return long_spellings.look;
    }
};

// --- the key forms ---------------------------------------------------------------------------------------------------

enum class form { string_lvalue, const_string_lvalue, string_rvalue, view_lvalue, view_rvalue, pointer_lvalue, pointer_rvalue, literal };

constexpr const char *
name_of(form f) noexcept {
    switch (f) {
        case form::string_lvalue:
            return "std::string &";
        case form::const_string_lvalue:
            return "const std::string &";
        case form::string_rvalue:
            return "std::string &&";
        case form::view_lvalue:
            return "std::string_view &";
        case form::view_rvalue:
            return "std::string_view &&";
        case form::pointer_lvalue:
            return "const char *&";
        case form::pointer_rvalue:
            return "const char *&&";
        case form::literal:
            return "literal";
    }
    return "?";
}

/// Hands `use` the bytes of a key in the form `F`: that form's type, that form's value category.
template <form F, std::size_t N, typename Use>
void
give(const char (&bytes)[N], Use &&use) {
    if constexpr (F == form::string_lvalue) {
        std::string key(bytes, N - 1);
        use(key);
    } else if constexpr (F == form::const_string_lvalue) {
        const std::string key(bytes, N - 1);
        use(key);
    } else if constexpr (F == form::string_rvalue) {
        use(std::string(bytes, N - 1));
    } else if constexpr (F == form::view_lvalue) {
        std::string_view key(bytes, N - 1);
        use(key);
    } else if constexpr (F == form::view_rvalue) {
        use(std::string_view(bytes, N - 1));
    } else if constexpr (F == form::pointer_lvalue) {
        const char *key = bytes;
        use(key);
    } else if constexpr (F == form::pointer_rvalue) {
        use(static_cast<const char *>(bytes));
    } else {
        use(bytes);
    }
}

template <form... F>
struct forms {};

/// The forms every operation takes.
using strings_views_and_literal =
    forms<form::string_lvalue, form::const_string_lvalue, form::string_rvalue, form::view_lvalue, form::view_rvalue, form::literal>;
/// With the default overload set, pointer lookup works but storage and key erase require an explicit view.
using pointers = forms<form::pointer_lvalue, form::pointer_rvalue>;

// --- the ways in -----------------------------------------------------------------------------------------------------

enum class put_by { emplace, try_emplace, subscript };

constexpr const char *
name_of(put_by by) noexcept {
    switch (by) {
        case put_by::emplace:
            return "emplace";
        case put_by::try_emplace:
            return "try_emplace";
        case put_by::subscript:
            return "operator[]";
    }
    return "?";
}

template <typename Map>
struct way_in {
    const char *by;
    const char *key_form;
    void (*run)(Map &);
};

template <typename Map, typename Key, put_by By, form F>
void
put(Map &map) {
    give<F>(Key::put(), [&map](auto &&key) {
        if constexpr (By == put_by::emplace)
            (void) map.emplace(std::forward<decltype(key)>(key), 1);
        else if constexpr (By == put_by::try_emplace)
            (void) map.try_emplace(std::forward<decltype(key)>(key), 1);
        else
            map[std::forward<decltype(key)>(key)] = 1;
    });
}

template <typename Map, typename Key>
void
put_by_initializer_list(Map &map) {
    map = Map{{std::string(Key::put()), 1}};
}

template <typename Map, typename Key, put_by By, form... F>
void
add_ways_in(std::vector<way_in<Map>> &out, forms<F...>) {
    (out.push_back(way_in<Map>{name_of(By), name_of(F), &put<Map, Key, By, F>}), ...);
}

template <typename Map, typename Key>
std::vector<way_in<Map>>
every_way_in() {
    std::vector<way_in<Map>> out;
    add_ways_in<Map, Key, put_by::emplace>(out, strings_views_and_literal{});
    add_ways_in<Map, Key, put_by::try_emplace>(out, strings_views_and_literal{});
    add_ways_in<Map, Key, put_by::subscript>(out, strings_views_and_literal{});
    out.push_back(way_in<Map>{"initializer list", name_of(form::const_string_lvalue), &put_by_initializer_list<Map, Key>});
    return out;
}

// --- the ways to reach an entry --------------------------------------------------------------------------------------

enum class reach_by { find, find_const, at, at_const, has, erase, emplace, try_emplace, subscript };

constexpr const char *
name_of(reach_by by) noexcept {
    switch (by) {
        case reach_by::find:
            return "find";
        case reach_by::find_const:
            return "find const";
        case reach_by::at:
            return "at";
        case reach_by::at_const:
            return "at const";
        case reach_by::has:
            return "has";
        case reach_by::erase:
            return "erase";
        case reach_by::emplace:
            return "emplace";
        case reach_by::try_emplace:
            return "try_emplace";
        case reach_by::subscript:
            return "operator[]";
    }
    return "?";
}

template <typename Map>
struct way_to_reach {
    const char *by;
    const char *key_form;
    bool (*run)(Map &);
};

/// Whether the entry is reached with the key in its other spelling. For the three operations that would store, reached
/// means the map met the entry it held and made no other.
template <typename Map, typename Key, reach_by By, form F>
bool
reached(Map &map) {
    bool met = false;
    give<F>(Key::look(), [&map, &met](auto &&key) {
        if constexpr (By == reach_by::find) {
            met = map.find(std::forward<decltype(key)>(key)) != map.end();
        } else if constexpr (By == reach_by::find_const) {
            met = std::as_const(map).find(std::forward<decltype(key)>(key)) != std::as_const(map).end();
        } else if constexpr (By == reach_by::at) {
            try {
                met = map.at(std::forward<decltype(key)>(key)) == 1;
            } catch (const std::out_of_range &) {
                met = false;
            }
        } else if constexpr (By == reach_by::at_const) {
            try {
                met = std::as_const(map).at(std::forward<decltype(key)>(key)) == 1;
            } catch (const std::out_of_range &) {
                met = false;
            }
        } else if constexpr (By == reach_by::has) {
            met = map.has(std::forward<decltype(key)>(key));
        } else if constexpr (By == reach_by::erase) {
            met = map.erase(std::forward<decltype(key)>(key)) == 1 && map.empty();
        } else if constexpr (By == reach_by::emplace) {
            met = !map.emplace(std::forward<decltype(key)>(key), 2).second && map.size() == 1 && map.begin()->second == 1;
        } else if constexpr (By == reach_by::try_emplace) {
            met = !map.try_emplace(std::forward<decltype(key)>(key), 2).second && map.size() == 1 && map.begin()->second == 1;
        } else {
            met = map[std::forward<decltype(key)>(key)] == 1 && map.size() == 1;
        }
    });
    return met;
}

template <typename Map, typename Key, reach_by By, form... F>
void
add_ways_to_reach(std::vector<way_to_reach<Map>> &out, forms<F...>) {
    (out.push_back(way_to_reach<Map>{name_of(By), name_of(F), &reached<Map, Key, By, F>}), ...);
}

template <typename Map, typename Key>
std::vector<way_to_reach<Map>>
every_way_to_reach() {
    std::vector<way_to_reach<Map>> out;
    add_ways_to_reach<Map, Key, reach_by::find>(out, strings_views_and_literal{});
    add_ways_to_reach<Map, Key, reach_by::find>(out, pointers{});
    add_ways_to_reach<Map, Key, reach_by::find_const>(out, strings_views_and_literal{});
    add_ways_to_reach<Map, Key, reach_by::find_const>(out, pointers{});
    add_ways_to_reach<Map, Key, reach_by::at>(out, strings_views_and_literal{});
    add_ways_to_reach<Map, Key, reach_by::at>(out, pointers{});
    add_ways_to_reach<Map, Key, reach_by::at_const>(out, strings_views_and_literal{});
    add_ways_to_reach<Map, Key, reach_by::at_const>(out, pointers{});
    add_ways_to_reach<Map, Key, reach_by::has>(out, strings_views_and_literal{});
    add_ways_to_reach<Map, Key, reach_by::has>(out, pointers{});
    add_ways_to_reach<Map, Key, reach_by::erase>(out, strings_views_and_literal{});
    add_ways_to_reach<Map, Key, reach_by::emplace>(out, strings_views_and_literal{});
    add_ways_to_reach<Map, Key, reach_by::try_emplace>(out, strings_views_and_literal{});
    add_ways_to_reach<Map, Key, reach_by::subscript>(out, strings_views_and_literal{});
    return out;
}

// --- the traits ------------------------------------------------------------------------------------------------------

/// How many times each of a trait's three functions ran.
template <typename Trait>
struct calls {
    inline static std::size_t convert  = 0;
    inline static std::size_t fold     = 0;
    inline static std::size_t in_place = 0;

    static void
    reset() noexcept {
        convert = fold = in_place = 0;
    }
};

/// Derives from the default trait and redefines `convert()` ALONE -- every signature the map calls -- to UPPER case:
/// The inherited buffer fold lowercases, so a letter distinguishes the two.
struct upper_convert_only : qb::string_to_lower {
    template <std::size_t N>
    static std::string
    convert(const char (&text)[N]) {
        ++calls<upper_convert_only>::convert;
        return upper_cased(std::string(text, N - 1));
    }
    static std::string
    convert(std::string const &text) {
        ++calls<upper_convert_only>::convert;
        return upper_cased(text);
    }
    static std::string
    convert(std::string &&text) {
        ++calls<upper_convert_only>::convert;
        return upper_cased(std::move(text));
    }
    static std::string
    convert(std::string_view const &text) {
        ++calls<upper_convert_only>::convert;
        return upper_cased(std::string(text));
    }
};

/// A derivative that names itself, with two matching shortcuts.
struct upper_named : qb::string_to_lower {
    using folds_as = upper_named;

    template <std::size_t N>
    static std::string
    convert(const char (&text)[N]) {
        ++calls<upper_named>::convert;
        return upper_cased(std::string(text, N - 1));
    }
    static std::string
    convert(std::string const &text) {
        ++calls<upper_named>::convert;
        return upper_cased(text);
    }
    static std::string
    convert(std::string &&text) {
        ++calls<upper_named>::convert;
        return upper_cased(std::move(text));
    }
    static std::string
    convert(std::string_view const &text) {
        ++calls<upper_named>::convert;
        return upper_cased(std::string(text));
    }
    static void
    fold(const char *src, char *dst, std::size_t n) noexcept {
        ++calls<upper_named>::fold;
        for (std::size_t i = 0; i < n; ++i)
            dst[i] = upper_of(src[i]);
    }
    static void
    fold_in_place(char *text, std::size_t n) noexcept {
        ++calls<upper_named>::in_place;
        for (std::size_t i = 0; i < n; ++i)
            text[i] = upper_of(text[i]);
    }
};

/// It inherits the name, which says whose folds these are: its base's.
struct lower_convert_over_named : upper_named {
    template <std::size_t N>
    static std::string
    convert(const char (&text)[N]) {
        ++calls<lower_convert_over_named>::convert;
        return lower_cased(std::string(text, N - 1));
    }
    static std::string
    convert(std::string const &text) {
        ++calls<lower_convert_over_named>::convert;
        return lower_cased(text);
    }
    static std::string
    convert(std::string &&text) {
        ++calls<lower_convert_over_named>::convert;
        return lower_cased(std::move(text));
    }
    static std::string
    convert(std::string_view const &text) {
        ++calls<lower_convert_over_named>::convert;
        return lower_cased(std::string(text));
    }
};

/// It names itself, with a buffer fold and a deleted in-place overload.
struct upper_named_without_in_place : qb::string_to_lower {
    using folds_as = upper_named_without_in_place;

    template <std::size_t N>
    static std::string
    convert(const char (&text)[N]) {
        ++calls<upper_named_without_in_place>::convert;
        return upper_cased(std::string(text, N - 1));
    }
    static std::string
    convert(std::string const &text) {
        ++calls<upper_named_without_in_place>::convert;
        return upper_cased(text);
    }
    static std::string
    convert(std::string &&text) {
        ++calls<upper_named_without_in_place>::convert;
        return upper_cased(std::move(text));
    }
    static std::string
    convert(std::string_view const &text) {
        ++calls<upper_named_without_in_place>::convert;
        return upper_cased(std::string(text));
    }
    static void
    fold(const char *src, char *dst, std::size_t n) noexcept {
        ++calls<upper_named_without_in_place>::fold;
        for (std::size_t i = 0; i < n; ++i)
            dst[i] = upper_of(src[i]);
    }
    static void fold_in_place(char *, std::size_t) = delete;
};

/// A release trait. Its unrelated in-place function lowercases.
struct upper_unnamed {
    template <std::size_t N>
    static std::string
    convert(const char (&text)[N]) {
        ++calls<upper_unnamed>::convert;
        return upper_cased(std::string(text, N - 1));
    }
    static std::string
    convert(std::string const &text) {
        ++calls<upper_unnamed>::convert;
        return upper_cased(text);
    }
    static std::string
    convert(std::string_view const &text) {
        ++calls<upper_unnamed>::convert;
        return upper_cased(std::string(text));
    }
    static void
    fold(const char *src, char *dst, std::size_t n) noexcept {
        ++calls<upper_unnamed>::fold;
        for (std::size_t i = 0; i < n; ++i)
            dst[i] = upper_of(src[i]);
    }
    static void
    fold_in_place(char *text, std::size_t n) noexcept {
        ++calls<upper_unnamed>::in_place;
        for (std::size_t i = 0; i < n; ++i)
            text[i] = lower_of(text[i]);
    }
};

/// What this file knows of a trait: its name in a case's name, and the case of the key it stores.
template <typename Trait>
struct about;
template <>
struct about<qb::string_to_lower> {
    static constexpr const char *name        = "default";
    static constexpr bool        upper_cases = false;
};
template <>
struct about<upper_convert_only> {
    static constexpr const char *name        = "convert_only";
    static constexpr bool        upper_cases = true;
};
template <>
struct about<upper_named> {
    static constexpr const char *name        = "named";
    static constexpr bool        upper_cases = true;
};
template <>
struct about<lower_convert_over_named> {
    static constexpr const char *name        = "convert_only_over_named";
    static constexpr bool        upper_cases = false;
};
template <>
struct about<upper_named_without_in_place> {
    static constexpr const char *name        = "named_without_fold_in_place";
    static constexpr bool        upper_cases = true;
};
template <>
struct about<upper_unnamed> {
    static constexpr const char *name        = "unnamed";
    static constexpr bool        upper_cases = true;
};

// --- the maps --------------------------------------------------------------------------------------------------------

template <typename Trait>
using hashed = qb::icase_unordered_map<int, Trait>;
template <typename Trait>
using ordered = qb::icase_map<int, Trait>;
/// A base map that looks no `std::string_view` up: every lookup of such a map converts.
template <typename Trait>
using converting = qb::icase_basic_map<qb::unordered_map<std::string, int>, Trait>;

template <typename Map>
struct trait_of;
template <typename Base, typename Trait>
struct trait_of<qb::icase_basic_map<Base, Trait>> {
    using type = Trait;
};

struct map_names {
    template <typename Map>
    static std::string
    GetName(int) {
        using trait = typename trait_of<Map>::type;
        return std::string(std::is_same_v<Map, hashed<trait>> ? "hashed_" : "ordered_") + about<trait>::name;
    }
};

/// Every way in crossed with every way to reach the entry, a fresh map each time.
template <typename Map, typename Key>
void
cross_every_way_in_with_every_way_to_reach() {
    using trait              = typename trait_of<Map>::type;
    const std::string stored = about<trait>::upper_cases ? upper_cased(Key::put()) : lower_cased(Key::put());
    const auto        in     = every_way_in<Map, Key>();
    const auto        reach  = every_way_to_reach<Map, Key>();
    ASSERT_EQ(in.size(), 19u) << "emplace, try_emplace and operator[] by six key forms, and the initializer list";
    ASSERT_EQ(reach.size(), 64u) << "nine operations by six key forms, and const char * for the five that take it";

    std::size_t stored_as_converted = 0;
    std::size_t crossings           = 0;
    std::size_t met                 = 0;
    std::string not_stored;
    std::string missed;
    for (const auto &put_in : in) {
        {
            Map map;
            put_in.run(map);
            ASSERT_EQ(map.size(), 1u) << put_in.by << " (" << put_in.key_form << ")";
            if (map.begin()->first == stored)
                ++stored_as_converted;
            else
                not_stored +=
                    std::string("\n  ") + put_in.by + " (" + put_in.key_form + ") stored \"" + map.begin()->first.substr(0, 14) + "\"";
        }
        for (const auto &reach_it : reach) {
            Map map;
            put_in.run(map);
            ++crossings;
            if (reach_it.run(map))
                ++met;
            else if (missed.size() < 2000)
                missed += std::string("\n  ") + put_in.by + " (" + put_in.key_form + ") -> " + reach_it.by + " (" + reach_it.key_form + ")";
        }
    }
    std::printf("[ crossings] %s, %s: %zu of %zu met the entry, %zu of %zu puts stored convert()'s key\n", map_names::GetName<Map>(0).c_str(),
                Key::name, met, crossings, stored_as_converted, in.size());
    EXPECT_EQ(stored_as_converted, in.size()) << Key::name << ": a put stored another key than the trait's convert() builds:" << not_stored;
    EXPECT_EQ(met, crossings) << Key::name << ": the entry was not met by (the first of them):" << missed;
}

template <typename Map>
class IcaseMapTrait : public ::testing::Test {};
using TraitMaps = ::testing::Types<hashed<qb::string_to_lower>, ordered<qb::string_to_lower>, hashed<upper_convert_only>,
                                   ordered<upper_convert_only>, hashed<upper_named>, ordered<upper_named>, hashed<lower_convert_over_named>,
                                   ordered<lower_convert_over_named>, hashed<upper_named_without_in_place>,
                                   ordered<upper_named_without_in_place>, hashed<upper_unnamed>, ordered<upper_unnamed>>;
TYPED_TEST_SUITE(IcaseMapTrait, TraitMaps, map_names);

/// Runs `check` on a fresh map of each of the two public kinds.
template <typename Trait, typename Check>
void
on_both_kinds(Check &&check) {
    {
        SCOPED_TRACE("qb::icase_unordered_map");
        hashed<Trait> map;
        check(map);
    }
    {
        SCOPED_TRACE("qb::icase_map");
        ordered<Trait> map;
        check(map);
    }
}

TYPED_TEST(IcaseMapTrait, EveryPutOfAShortKeyIsFoundByEveryLookup) {
    cross_every_way_in_with_every_way_to_reach<TypeParam, short_key>();
}

TYPED_TEST(IcaseMapTrait, EveryPutOfALongKeyIsFoundByEveryLookup) {
    cross_every_way_in_with_every_way_to_reach<TypeParam, long_key>();
}

TEST(IcaseMapTraitPaths, OnlyATraitThatNamesItselfSaysItsFoldsAreItsOwn) {
    EXPECT_TRUE(qb::detail::icase_names_itself<qb::string_to_lower>);
    EXPECT_FALSE(qb::detail::icase_names_itself<upper_convert_only>);
    EXPECT_TRUE(qb::detail::icase_names_itself<upper_named>);
    EXPECT_FALSE(qb::detail::icase_names_itself<lower_convert_over_named>);
    EXPECT_FALSE(qb::detail::icase_names_itself<upper_unnamed>);
    EXPECT_EQ(qb::icase_unordered_map<int>::lookup_fold_capacity, 128u);
    EXPECT_EQ(qb::icase_map<int>::lookup_fold_capacity, 128u);
}

// The trait of the header comment: above the default trait, convert() alone. Every key goes through it -- the string a
// caller gives up and the short key of a lookup too -- and the map says so in lookup_fold_capacity.
TEST(IcaseMapTraitPaths, ATraitThatInheritsItsFoldsHasEveryKeyConverted) {
    using trait = upper_convert_only;
    on_both_kinds<trait>([](auto &map) {
        using Map = std::remove_reference_t<decltype(map)>;
        EXPECT_EQ(Map::lookup_fold_capacity, 0u) << "the fold() in sight is the base's: no lookup of this map folds on the stack";

        calls<trait>::reset();
        EXPECT_TRUE(map.emplace(std::string("Content-Type"), 1).second);
        EXPECT_EQ(calls<trait>::convert, 1u) << "a std::string given up is converted: there is no opt-in";
        EXPECT_EQ(map.begin()->first, "CONTENT-TYPE");

        calls<trait>::reset();
        EXPECT_TRUE(map.has("content-type"));
        EXPECT_NE(map.find(std::string_view("CONTENT-type")), map.end());
        EXPECT_EQ(calls<trait>::convert, 2u) << "a short lookup key is converted";

        // The same key by another form is the same entry, whichever form came first.
        EXPECT_FALSE(map.emplace("cONTENT-tYPE", 2).second);
        EXPECT_FALSE(map.try_emplace(std::string("content-TYPE"), 3).second);
        map[std::string("CONTENT-type")] = 4;
        EXPECT_EQ(map.size(), 1u);
        EXPECT_EQ(map.at("Content-Type"), 4);
        EXPECT_EQ(map.erase(std::string("content-type")), 1u);
        EXPECT_TRUE(map.empty());
    });
}

// A base map that looks no view up converts every lookup key whatever the trait; what it stores for a string given up is
// the trait's question all the same.
TEST(IcaseMapTraitPaths, ABaseMapWithoutViewLookupStoresOneKeyForSuchATraitToo) {
    converting<upper_convert_only> map;
    EXPECT_TRUE(map.emplace("Content-Type", 1).second);
    EXPECT_FALSE(map.emplace(std::string("cONTENT-tYPE"), 2).second) << "a std::string given up made a second entry";
    EXPECT_EQ(map.size(), 1u);
    EXPECT_EQ(map.begin()->first, "CONTENT-TYPE");
    EXPECT_TRUE(map.has(std::string("content-type")));
}

// A trait that opts in is served by its own three: fold() for a lookup key that fits the stack buffer,
// fold_in_place() for a std::string given up, convert() for the rest.
TEST(IcaseMapTraitPaths, ATraitThatOptsInIsServedByItsOwnFolds) {
    using trait = upper_named;
    on_both_kinds<trait>([](auto &map) {
        using Map = std::remove_reference_t<decltype(map)>;
        EXPECT_EQ(Map::lookup_fold_capacity, 128u);

        calls<trait>::reset();
        EXPECT_TRUE(map.emplace(std::string("Content-Type"), 1).second);
        EXPECT_EQ(calls<trait>::in_place, 1u) << "a std::string given up is folded where it is";
        EXPECT_EQ(calls<trait>::convert, 0u);
        const std::string kept = "Content-Length";
        map[kept]              = 2;
        EXPECT_EQ(calls<trait>::convert, 1u) << "a key the caller keeps is converted";
        EXPECT_EQ(calls<trait>::in_place, 1u);
        EXPECT_TRUE(map.has("CONTENT-TYPE") && map.has("CONTENT-LENGTH"));

        calls<trait>::reset();
        EXPECT_TRUE(map.has("content-type"));
        EXPECT_EQ(map.at(std::string("content-length")), 2);
        EXPECT_EQ(map.erase(std::string_view("cONTENT-tYPE")), 1u);
        EXPECT_EQ(calls<trait>::fold, 3u) << "one stack fold a short lookup";
        EXPECT_EQ(calls<trait>::convert, 0u);

        calls<trait>::reset();
        EXPECT_FALSE(map.has(std::string(200, 'k')));
        EXPECT_EQ(calls<trait>::convert, 1u) << "a key past the stack buffer is converted";
        EXPECT_EQ(calls<trait>::fold, 0u);
    });
}

// A trait that opts in answers for BOTH names in sight. This one has a fold() of its own and no fold_in_place():
// its deleted overload leaves conversion in charge of insertion.
TEST(IcaseMapTraitPaths, ATraitThatOptsInAndDeletesFoldInPlaceHasAStringGivenUpConverted) {
    using trait = upper_named_without_in_place;
    EXPECT_TRUE(qb::detail::icase_names_itself<trait>);
    on_both_kinds<trait>([](auto &map) {
        using Map = std::remove_reference_t<decltype(map)>;
        EXPECT_EQ(Map::lookup_fold_capacity, 128u);

        calls<trait>::reset();
        EXPECT_TRUE(map.emplace(std::string("Content-Type"), 1).second);
        EXPECT_FALSE(map.try_emplace(std::string("cONTENT-tYPE"), 2).second);
        EXPECT_EQ(calls<trait>::convert, 2u) << "a std::string given up is converted: the trait offers no fold_in_place()";
        EXPECT_EQ(map.begin()->first, "CONTENT-TYPE");

        calls<trait>::reset();
        EXPECT_TRUE(map.has("content-type"));
        EXPECT_EQ(map.erase(std::string_view("CONTENT-type")), 1u);
        EXPECT_EQ(calls<trait>::fold, 2u) << "one stack fold a short lookup";
        EXPECT_EQ(calls<trait>::convert, 0u);
    });
}

// One level further: the base opts in, the derived trait redefines convert() alone. The folds in sight are the
// base's, and none of them runs.
TEST(IcaseMapTraitPaths, ATraitDerivedFromOneThatOptsInHasEveryKeyConverted) {
    using trait = lower_convert_over_named;
    on_both_kinds<trait>([](auto &map) {
        using Map = std::remove_reference_t<decltype(map)>;
        EXPECT_EQ(Map::lookup_fold_capacity, 0u);

        calls<trait>::reset();
        calls<upper_named>::reset();
        EXPECT_TRUE(map.emplace(std::string("Content-Type"), 1).second);
        EXPECT_FALSE(map.try_emplace("CONTENT-TYPE", 2).second);
        EXPECT_TRUE(map.has("cONTENT-tYPE"));
        EXPECT_EQ(map.begin()->first, "content-type");
        EXPECT_EQ(calls<trait>::convert, 3u);
        EXPECT_EQ(calls<upper_named>::fold, 0u) << "the base's fold() ran for a trait that redefines convert()";
        EXPECT_EQ(calls<upper_named>::in_place, 0u) << "the base's fold_in_place() ran for a trait that redefines convert()";
        EXPECT_EQ(calls<upper_named>::convert, 0u);
    });
}

// A trait written for 3.3.0 keeps what 3.3.0 gave it -- its fold() for a short lookup key, no std::string built -- and
// is asked for nothing 3.3.0 did not ask: a string given up goes through its convert(), and its own fold_in_place, which
// is no fold of the map's, never runs.
TEST(IcaseMapTraitPaths, ATraitWithoutOptInKeepsItsFoldAndIsNotAskedForFoldInPlace) {
    using trait = upper_unnamed;
    on_both_kinds<trait>([](auto &map) {
        using Map = std::remove_reference_t<decltype(map)>;
        EXPECT_EQ(Map::lookup_fold_capacity, 128u);

        calls<trait>::reset();
        EXPECT_TRUE(map.emplace(std::string("Content-Type"), 1).second);
        EXPECT_TRUE(map.try_emplace(std::string("Content-Length"), 2).second);
        map[std::string("Accept")] = 3;
        EXPECT_EQ(calls<trait>::convert, 3u) << "a std::string given up is converted";
        EXPECT_EQ(calls<trait>::in_place, 0u) << "the map called a member it asks only a trait that opts in for";
        EXPECT_TRUE(map.has("CONTENT-TYPE") && map.has("CONTENT-LENGTH") && map.has("ACCEPT"));

        calls<trait>::reset();
        EXPECT_TRUE(map.has("content-type"));
        EXPECT_EQ(map.at(std::string("content-length")), 2);
        EXPECT_EQ(map.erase(std::string_view("accept")), 1u);
        EXPECT_EQ(calls<trait>::fold, 3u) << "one stack fold a short lookup, as in 3.3.0";
#ifdef NDEBUG
        EXPECT_EQ(calls<trait>::convert, 0u);
#else
        EXPECT_EQ(calls<trait>::convert, 3u) << "an assertion a lookup compares the two";
#endif
    });
}

// --- which fold a lookup trusts ----------------------------------------------------------------------------------------

/// Two functions that agree, to UPPER case.
#define QB_TEST_UPPER_CONVERT                           \
    static std::string convert(std::string_view text) { \
        return upper_cased(std::string(text));          \
    }
#define QB_TEST_UPPER_FOLD                                                 \
    static void fold(const char *src, char *dst, std::size_t n) noexcept { \
        for (std::size_t i = 0; i < n; ++i)                                \
            dst[i] = upper_of(src[i]);                                     \
    }

struct keeps_all : qb::string_to_lower {};
struct keeps_all_final final : qb::string_to_lower {};
struct keeps_all_virtually : virtual qb::string_to_lower {};
struct keeps_all_too : qb::string_to_lower {};
/// `string_to_lower` is a base of it twice: neither of the two can be named.
struct keeps_all_twice
    : keeps_all
    , keeps_all_too {};
/// It imports the converters of a base that is not public.
struct imports_all_privately : private qb::string_to_lower {
    using qb::string_to_lower::convert;
    using qb::string_to_lower::fold;
};
/// Two traits with a `fold_in_place` of their own, over one that has none, and which do not name themselves.
struct adds_fold_in_place : qb::string_to_lower {
    static void
    fold_in_place(char *text, std::size_t n) noexcept {
        for (std::size_t i = 0; i < n; ++i)
            text[i] = '?';
    }
};
struct names_itself_without_fold_in_place : qb::string_to_lower {
    using folds_as = names_itself_without_fold_in_place;
};
struct adds_fold_in_place_over_named : names_itself_without_fold_in_place {
    static void
    fold_in_place(char *text, std::size_t n) noexcept {
        adds_fold_in_place::fold_in_place(text, n);
    }
};
struct redeclares_convert_final final : qb::string_to_lower {
    QB_TEST_UPPER_CONVERT
};
struct redeclares_convert_virtually : virtual qb::string_to_lower {
    QB_TEST_UPPER_CONVERT
};
struct redeclares_convert_privately : private qb::string_to_lower {
    using qb::string_to_lower::fold;
    QB_TEST_UPPER_CONVERT
};
struct imports_fold_and_redeclares_convert : qb::string_to_lower {
    using qb::string_to_lower::fold;
    QB_TEST_UPPER_CONVERT
};
struct redeclares_both : qb::string_to_lower {
    QB_TEST_UPPER_CONVERT
    QB_TEST_UPPER_FOLD
};
struct redeclares_both_final final : qb::string_to_lower {
    QB_TEST_UPPER_CONVERT
    QB_TEST_UPPER_FOLD
};
struct redeclares_fold_over_convert : imports_fold_and_redeclares_convert {
    QB_TEST_UPPER_FOLD
};
/// It names itself, and what derives from it keeps both functions.
struct names_itself_by_a_view {
    using folds_as = names_itself_by_a_view;
    QB_TEST_UPPER_CONVERT
    QB_TEST_UPPER_FOLD
};
struct keeps_all_of_a_named_final final : names_itself_by_a_view {};
struct keeps_all_of_a_named_virtually : virtual names_itself_by_a_view {};
struct redeclares_convert_over_named_final final : upper_named {
    static std::string
    convert(std::string_view text) {
        return lower_cased(std::string(text));
    }
};
/// It imports the converters, and one of its own serves a string as well, and as they do.
struct imports_convert_and_adds_a_strings : qb::string_to_lower {
    using qb::string_to_lower::convert;
    static std::string
    convert(const std::string &text) {
        return lower_cased(text);
    }
};
/// They import the converters, and override some: a string and a view, or a character array alone.
#define QB_TEST_UPPER_STRING_AND_VIEW                       \
    static std::string convert(const std::string &t) {      \
        return upper_cased(t);                              \
    }                                                       \
    static std::string convert(const std::string_view &t) { \
        return upper_cased(std::string(t));                 \
    }
struct imports_convert_and_redeclares_two : qb::string_to_lower {
    using qb::string_to_lower::convert;
    QB_TEST_UPPER_STRING_AND_VIEW
};
struct imports_convert_and_redeclares_two_virtually : virtual qb::string_to_lower {
    using qb::string_to_lower::convert;
    QB_TEST_UPPER_STRING_AND_VIEW
};
struct imports_convert_and_redeclares_two_final final : qb::string_to_lower {
    using qb::string_to_lower::convert;
    QB_TEST_UPPER_STRING_AND_VIEW
};
struct imports_convert_and_redeclares_the_array : qb::string_to_lower {
    using qb::string_to_lower::convert;
    template <std::size_t N>
    static std::string
    convert(const char (&text)[N]) {
        return upper_cased(std::string(text, N - 1));
    }
};
#undef QB_TEST_UPPER_STRING_AND_VIEW
#undef QB_TEST_UPPER_FOLD
#undef QB_TEST_UPPER_CONVERT

template <typename Trait>
void
expect_every_short_key_found(std::size_t capacity) {
    on_both_kinds<Trait>([capacity](auto &map) {
        EXPECT_EQ(std::remove_reference_t<decltype(map)>::lookup_fold_capacity, capacity);
        map[std::string("Content-Type")] = 1;
        EXPECT_TRUE(map.has("cONTENT-tYPE"));
        EXPECT_TRUE(map.has(std::string("CONTENT-TYPE")));
        EXPECT_EQ(map.erase(std::string_view("content-type")), 1u);
    });
}

// A fold() agrees with the convert() it was written beside: a trait that redeclares neither, or both, has its short keys
// folded with no string built, as in 3.3.0.
TEST(IcaseMapTraitPaths, AFoldServesTheConvertItWasWrittenBeside) {
    expect_every_short_key_found<keeps_all>(128u);
    expect_every_short_key_found<keeps_all_final>(128u);
    expect_every_short_key_found<keeps_all_virtually>(128u);
    expect_every_short_key_found<keeps_all_twice>(128u);
    expect_every_short_key_found<imports_all_privately>(128u);
    expect_every_short_key_found<imports_convert_and_adds_a_strings>(128u);
    expect_every_short_key_found<keeps_all_of_a_named_final>(128u);
    expect_every_short_key_found<keeps_all_of_a_named_virtually>(128u);
    expect_every_short_key_found<redeclares_both>(128u);
    expect_every_short_key_found<redeclares_both_final>(128u);
    expect_every_short_key_found<redeclares_fold_over_convert>(128u);
}

// One that keeps its base's fold() under a convert() of its own has parted them, however it is built on the base.
TEST(IcaseMapTraitPaths, AFoldKeptUnderAnotherConvertServesNoLookup) {
    expect_every_short_key_found<redeclares_convert_final>(0u);
    expect_every_short_key_found<redeclares_convert_virtually>(0u);
    expect_every_short_key_found<redeclares_convert_privately>(0u);
    expect_every_short_key_found<imports_fold_and_redeclares_convert>(0u);
    expect_every_short_key_found<redeclares_convert_over_named_final>(0u);
    expect_every_short_key_found<imports_convert_and_redeclares_two>(0u);
    expect_every_short_key_found<imports_convert_and_redeclares_two_virtually>(0u);
    expect_every_short_key_found<imports_convert_and_redeclares_the_array>(0u);
}

// The map asks for a fold_in_place() the trait that names itself, or what it has from a base that does. A function of that
// name in any other is the program's, for a use of its own: a string given up is converted, as in 3.3.0.
TEST(IcaseMapTraitPaths, AFoldInPlaceOfATraitThatDoesNotNameItselfIsNotTheMaps) {
    const auto check = [](auto &map) {
        EXPECT_TRUE(map.try_emplace(std::string("Content-Security-Policy-Report-Only"), 1).second);
        EXPECT_EQ(map.begin()->first, "content-security-policy-report-only");
        EXPECT_TRUE(map.has("CONTENT-SECURITY-POLICY-REPORT-ONLY"));
    };
    on_both_kinds<adds_fold_in_place>(check);
    on_both_kinds<adds_fold_in_place_over_named>(check);
}

struct account {
    std::string name;
};
/// A converter for an `account`, whose body no string has the member for: the two ways to write it for any key.
#define QB_TEST_ACCOUNT_DEDUCED                        \
    template <typename Key>                            \
    static auto convert(const Key &key) {              \
        return qb::string_to_lower::convert(key.name); \
    }
#define QB_TEST_ACCOUNT_WRITTEN                        \
    template <typename Key>                            \
    static std::string convert(const Key &key) {       \
        return qb::string_to_lower::convert(key.name); \
    }
struct converts_accounts : qb::string_to_lower {
    using qb::string_to_lower::convert;
    static std::string
    convert(const account &key) {
        return qb::string_to_lower::convert(key.name);
    }
};
struct converts_accounts_deduced : qb::string_to_lower {
    using qb::string_to_lower::convert;
    QB_TEST_ACCOUNT_DEDUCED
};
struct converts_accounts_written : qb::string_to_lower {
    using qb::string_to_lower::convert;
    QB_TEST_ACCOUNT_WRITTEN
};
struct converts_accounts_final final : qb::string_to_lower {
    using qb::string_to_lower::convert;
    QB_TEST_ACCOUNT_DEDUCED
};
struct converts_accounts_written_final final : qb::string_to_lower {
    using qb::string_to_lower::convert;
    QB_TEST_ACCOUNT_WRITTEN
};
struct converts_accounts_constrained final : qb::string_to_lower {
    using qb::string_to_lower::convert;
    template <typename Key>
    requires requires(const Key &key) { key.name; }
    static auto
    convert(const Key &key) {
        return qb::string_to_lower::convert(key.name);
    }
};
struct converts_accounts_virtually : virtual qb::string_to_lower {
    using qb::string_to_lower::convert;
    QB_TEST_ACCOUNT_DEDUCED
};
struct converts_accounts_privately : private qb::string_to_lower {
    using qb::string_to_lower::convert;
    using qb::string_to_lower::fold;
    QB_TEST_ACCOUNT_DEDUCED
};
struct converts_accounts_named final : qb::string_to_lower {
    using folds_as = converts_accounts_named;
    using qb::string_to_lower::convert;
    QB_TEST_ACCOUNT_DEDUCED
};
/// Two that import no other: their maps are of accounts alone.
struct converts_only_accounts : qb::string_to_lower {
    QB_TEST_ACCOUNT_DEDUCED
};
struct converts_only_accounts_final final : qb::string_to_lower {
    QB_TEST_ACCOUNT_DEDUCED
};
#undef QB_TEST_ACCOUNT_DEDUCED
#undef QB_TEST_ACCOUNT_WRITTEN

// A trait that imports the converters of string_to_lower and adds one for keys of its own has parted nothing: a string
// still picks the converter the fold was written beside. The generic one is not looked into, on no compiler.
TEST(IcaseMapTraitPaths, ATraitWithAConverterForItsOwnKeysIsServedByItsFold) {
    const auto check = [](auto &map) {
        EXPECT_EQ(std::remove_reference_t<decltype(map)>::lookup_fold_capacity, 128u);
        map[account{"Alice"}] = 1;
        EXPECT_EQ(map.begin()->first, "alice");
        EXPECT_TRUE(map.has(account{"aLICE"}));
        EXPECT_TRUE(map.has("ALICE"));
        EXPECT_EQ(map.erase(std::string("aLICE")), 1u);
    };
    on_both_kinds<converts_accounts>(check);
    on_both_kinds<converts_accounts_deduced>(check);
    on_both_kinds<converts_accounts_written>(check);
    on_both_kinds<converts_accounts_final>(check);
    on_both_kinds<converts_accounts_written_final>(check);
    on_both_kinds<converts_accounts_constrained>(check);
    on_both_kinds<converts_accounts_virtually>(check);
    on_both_kinds<converts_accounts_privately>(check);
    on_both_kinds<converts_accounts_named>(check);
}

TEST(IcaseMapTraitPaths, ATraitThatConvertsOnlyItsOwnKeysTakesThem) {
    const auto check = [](auto &map) {
        map[account{"Alice"}] = 1;
        EXPECT_EQ(map.begin()->first, "alice");
        EXPECT_TRUE(map.has(account{"aLICE"}));
        EXPECT_EQ(map.erase(account{"ALICE"}), 1u);
    };
    on_both_kinds<converts_only_accounts>(check);
    on_both_kinds<converts_only_accounts_final>(check);
}

/// It keeps the fold() of a trait that does not name itself: nothing says that the two were not written to agree.
struct lower_convert_over_unnamed : upper_unnamed {
    static std::string
    convert(std::string_view text) {
        return lower_cased(std::string(text));
    }
};

template <typename Trait>
void
expect_a_short_key_missed() {
    const auto look_up = [] {
        hashed<Trait> map;
        map[std::string("Content-Type")] = 1;
        EXPECT_FALSE(map.has("Content-Type"));
    };
#ifdef NDEBUG
    look_up();
#else
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    EXPECT_DEATH(look_up(), "disagree");
#endif
}

// Its short keys are missed, as in 3.3.0: a build with assertions stops at the first lookup and says why.
TEST(IcaseMapTraitPathsDeathTest, AFoldThatDisagreesWithConvertStopsABuildWithAssertions) {
    expect_a_short_key_missed<lower_convert_over_unnamed>();
}

// clang alone cannot tell that a final trait overrides the converters it imports. It serves it as 3.3.0 did, and says so.
TEST(IcaseMapTraitPathsDeathTest, AFinalTraitThatOverridesTheConvertersItImports) {
#ifdef __clang__
    expect_a_short_key_missed<imports_convert_and_redeclares_two_final>();
#else
    expect_every_short_key_found<imports_convert_and_redeclares_two_final>(0u);
#endif
}

} // namespace icase_map_trait_test
