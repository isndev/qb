/**
 * @file qb/tests/io/system/udp/dialects/io-alone.cpp
 * @brief The one line every async header leads to, compiled in a DIALECT that lacks a character type (Huly QB-1284)
 *        -- a BUILD witness, never a test: nothing links this unit, nothing runs it.
 *
 * Under `-std=c++20 -fno-char8_t` (g++, clang) and `/std:c++20 /Zc:char8_t-` (cl, clang-cl) -- the switches a code
 * base that passes `u8""` literals as `char const *` builds with -- `char8_t` is no keyword. An arm once named it
 * unguarded in `qb::io::async::detail::reads_as_a_character`, a non-dependent name read when the header is parsed:
 * "'char8_t' was not declared in this scope" for EVERY translation unit that includes an async header, a datagram in
 * it or not. The arm is guarded (`__cpp_char8_t`); in the default dialect of every build tree the guarded
 * concept and the unguarded one are the same tokens, so no suite and no lane read the guard. This unit
 * is compiled with the tests in every tree, in the dialect tests/io/system/CMakeLists.txt gives it, and that build
 * fails when the guard goes.
 *
 * The unit says the dialect it expects, and does not compile in another: a switch that did nothing is no witness.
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

#include <qb/io/async/io.h>

#include "dialect.h"
