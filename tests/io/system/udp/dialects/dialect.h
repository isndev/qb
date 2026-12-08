/**
 * @file qb/tests/io/system/udp/dialects/dialect.h
 * @brief The dialect a unit of the dialect witnesses is compiled in, ASSERTED (Huly QB-1284, round 18): a unit built
 *        with a switch that did nothing would read the default dialect and hold no guard.
 *
 * tests/io/system/CMakeLists.txt gives each unit its switch and says which with ONE definition:
 *   QB_TEST_DIALECT_NO_CHAR8_T   `-fno-char8_t` (g++, clang, Apple clang) or `/Zc:char8_t-` (cl, clang-cl): `char8_t`
 *                                is no keyword, and `__cpp_char8_t` is not defined
 *   QB_TEST_DIALECT_NO_WCHAR_T   `/Zc:wchar_t-` (cl, clang-cl): `wchar_t` is a typedef of `unsigned short`
 * Included LAST by a unit, so that the headers it witnesses are read with nothing before them.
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

#ifndef QB_TESTS_IO_SYSTEM_UDP_DIALECTS_DIALECT_H
#define QB_TESTS_IO_SYSTEM_UDP_DIALECTS_DIALECT_H

#include <type_traits>

#if defined(QB_TEST_DIALECT_NO_CHAR8_T) == defined(QB_TEST_DIALECT_NO_WCHAR_T)
#error "a dialect witness is compiled with exactly one of QB_TEST_DIALECT_NO_CHAR8_T and QB_TEST_DIALECT_NO_WCHAR_T"
#endif

#if defined(QB_TEST_DIALECT_NO_CHAR8_T) && defined(__cpp_char8_t)
#error "this unit is to be compiled where `char8_t` is no keyword (-fno-char8_t, /Zc:char8_t-): the switch did nothing"
#endif

#ifdef QB_TEST_DIALECT_NO_WCHAR_T
static_assert(std::is_same_v<wchar_t, unsigned short>,
              "this unit is to be compiled where `wchar_t` is `unsigned short` (/Zc:wchar_t-): the switch did nothing");
#else
static_assert(!std::is_same_v<wchar_t, unsigned short>, "`wchar_t` is a type of its own in this dialect");
#endif

#endif // QB_TESTS_IO_SYSTEM_UDP_DIALECTS_DIALECT_H
