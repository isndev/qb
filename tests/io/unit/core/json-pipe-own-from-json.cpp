/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/core/json-pipe-own-from-json.cpp
 * @brief A program that says itself how a json fills a `qb::allocator::pipe<char>` is the one that is asked.
 *
 * pipe.h deletes a `from_json` for a pipe: MSVC's own compiler took a `qb::json` for convertible to one through nlohmann's
 * conversion to an array (Huly QB-1284). A program of 3.3.0 may have written that conversion, in the two places nlohmann
 * looks: a `from_json` in the pipe's namespace, and a specialization of its serializer. Each makes a json convertible to
 * a pipe in the WHOLE program, so each stands here, away from json-pipe.cpp, and the two are two programs:
 *   - without a definition: `from_json` functions in `qb::allocator`, one for `qb::json` and two templates;
 *   - QB_TEST_OWN_SERIALIZER: `nlohmann::adl_serializer<qb::allocator::pipe<char>>`.
 *
 * Pure in-memory transform -- NO socket, NO event loop --: a strict `unit` test.
 */

#include <cstdint>
#include <map>
#include <string>
#include <type_traits>
#include <vector>

#include <gtest/gtest.h>

#include <qb/json.h>
#include <qb/system/allocator/pipe.h>

#ifdef QB_TEST_OWN_SERIALIZER

template <>
struct nlohmann::adl_serializer<qb::allocator::pipe<char>> {
    static void
    from_json(qb::json const &from, qb::allocator::pipe<char> &into) {
        into << "the serializer: " << from.get<std::string>();
    }
};

/**
 * @test A program's specialization of nlohmann's serializer for the pipe is what `json.get<pipe>()` calls.
 */
TEST(JsonPipeOwnFromJson, ASpecializedSerializerIsTheOneThatIsCalled) {
    const qb::json text = "octets";
    EXPECT_EQ(text.get<qb::allocator::pipe<char>>().str(), "the serializer: octets");
    qb::allocator::pipe<char> into;
    text.get_to(into);
    EXPECT_EQ(into.str(), "the serializer: octets");
}

#else

namespace json_pipe_own {

/// Two json types beside `qb::json`, so that each of the three functions below has a json of its own.
using ordered = nlohmann::ordered_json;
using floats  = nlohmann::basic_json<std::map, std::vector, std::string, bool, std::int64_t, std::uint64_t, float>;

} // namespace json_pipe_own

namespace qb::allocator {

/// The commonest: a function that names both.
inline void
from_json(qb::json const &from, pipe<char> &into) {
    into << "a function: " << from.get<std::string>();
}
/// A template over the json.
template <typename Json>
requires std::is_same_v<Json, json_pipe_own::ordered>
void
from_json(Json const &from, pipe<char> &into) {
    into << "a template: " << from.template get<std::string>();
}
/// A template over the json and the item of the pipe, which it does not name.
template <typename Json, typename Item>
void
from_json(Json const &from, pipe<Item> &into) {
    into << "a template of any pipe: " << from.template get<std::string>();
}

} // namespace qb::allocator

/**
 * @test A program's `from_json` in the pipe's namespace is what `json.get<pipe>()` calls: a function, a template over the
 *       json, a template over the json and the pipe's item.
 * @brief Each names a pipe in its second parameter, and the one pipe.h deletes names none: its parameter is deduced
 *        whole, so any of the three is the more specialized. With `pipe<T> &` there, the last would be as good a match,
 *        and the deleted one, being constrained, the one chosen.
 */
TEST(JsonPipeOwnFromJson, AFromJsonInThePipesNamespaceIsTheOneThatIsCalled) {
    const qb::json text = "octets";
    EXPECT_EQ(text.get<qb::allocator::pipe<char>>().str(), "a function: octets");
    qb::allocator::pipe<char> into;
    text.get_to(into);
    EXPECT_EQ(into.str(), "a function: octets");

    const json_pipe_own::ordered ordered = "octets";
    EXPECT_EQ(ordered.get<qb::allocator::pipe<char>>().str(), "a template: octets");

    const json_pipe_own::floats floats = "octets";
    EXPECT_EQ(floats.get<qb::allocator::pipe<char>>().str(), "a template of any pipe: octets");
}

#endif // QB_TEST_OWN_SERIALIZER
