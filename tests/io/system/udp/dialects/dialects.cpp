/**
 * @file qb/tests/io/system/udp/dialects/dialects.cpp
 * @brief What a datagram object's `publish(data, x)` takes for a count and for a character, in a DIALECT that lacks a
 *        character type (Huly QB-1284, rounds 17 and 18) -- a BUILD witness, never a test: nothing links this unit,
 *        nothing runs it. Its twin in the default dialect is datagram-spellings.cpp.
 *
 * tests/io/system/CMakeLists.txt compiles this file with the tests of every tree, once in each dialect the compiler
 * has a switch for:
 *   -fno-char8_t, /Zc:char8_t-    `char8_t` is no keyword: nothing names it, and the header compiles (round 16's did
 *                                 not: mutant U198, the arm unguarded);
 *   /Zc:wchar_t- (cl, clang-cl)   `wchar_t` IS `unsigned short`: `std::uint16_t` must stay a count -- refused. Round 16
 *                                 read it as a character there: `publish(data, std::uint16_t{n})` was two operands,
 *                                 the text and the count's digits (mutant U199, the arm that asks nothing of what
 *                                 `wchar_t` is: the first static_assert below fails).
 * In the default dialect of every tree the guarded concept and the unguarded one are the same tokens: without this
 * unit no suite and no lane reads either guard (review 16, m1).
 *
 * The class is `async::udp::server`'s own: the refusal is the async base's deleted overload.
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
 * @ingroup Tests
 */

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

#include <qb/io/async.h>
#include <qb/io/async/udp/client.h>
#include <qb/io/async/udp/server.h>

#include "dialect.h"

namespace datagram_dialects_test {

class Server : public qb::io::async::udp::server<Server> {};
class Client : public qb::io::async::udp::client<Client> {};

template <typename Object, typename... Args>
concept publishes = requires(Object &object, Args &&...args) { object.publish(std::forward<Args>(args)...); };

// A count of sixteen bits is a count in EVERY dialect: refused, never the text and its digits.
static_assert(!publishes<Server, char const *, std::uint16_t>, "publish(data, std::uint16_t{n}) reads as publish(data, size): refused");
static_assert(!publishes<Server, char const *, unsigned short>, "publish(data, (unsigned short) n) reads as publish(data, size): refused");
static_assert(!publishes<Client, char const *, std::uint16_t>, "publish(data, std::uint16_t{n}) reads as publish(data, size): refused");
static_assert(!publishes<Server, char const *, std::size_t>);
static_assert(!publishes<Server, char const *, int>);
static_assert(!publishes<Server, char const *, unsigned char>);
static_assert(!publishes<Server, char const *, signed char>);
// A character or a `bool` is none.
static_assert(publishes<Server, char const *, char>);
static_assert(publishes<Server, char const *, bool>);
static_assert(publishes<Server, char const *, char16_t>);
static_assert(publishes<Server, char const *, char32_t>);
static_assert(publishes<Client, char const *, char>);
// `wchar_t` is a character exactly where it is a type of its own: under `/Zc:wchar_t-` it is `unsigned short`, the
// count refused above. No macro tells the two apart here, as none does in the concept (round 18).
static_assert(publishes<Server, char const *, wchar_t> == !std::is_same_v<wchar_t, unsigned short>,
              "wchar_t reads as a character exactly where it is a type of its own");
static_assert(publishes<Client, char const *, wchar_t> == !std::is_same_v<wchar_t, unsigned short>);
// `char8_t` is a character where the dialect has it (`__cpp_char8_t` is the standard's own feature-test macro: the name
// cannot be written where it is not a keyword).
#ifdef __cpp_char8_t
static_assert(publishes<Server, char const *, char8_t>, "char8_t is a character where the dialect has it");
#endif

} // namespace datagram_dialects_test
