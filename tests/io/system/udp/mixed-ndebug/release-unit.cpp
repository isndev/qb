/**
 * @file qb/tests/io/system/udp/mixed-ndebug/release-unit.cpp
 * @brief The unit of datagram-mixed-ndebug.cpp's program compiled WITH NDEBUG, whatever the build tree defines -- it
 *        defines it itself, before its first header --, and optimized (tests/io/system/CMakeLists.txt gives this file
 *        its own optimization where the tree's mode has none): a constructor of the builder that keeps nothing and a
 *        destructor that forgets nothing (Huly QB-1284, rounds 16 and 17).
 *
 * Its two functions are FLATTENED where the compiler has the attribute: the builder's constructor and destructor are
 * weak symbols, and a call this unit left out of line is resolved by the linker to the FIRST definition it met -- the
 * Debug unit's, which stands before this one in the link. Inlined, they are this unit's own. Where a compiler keeps
 * one out of line all the same, the test's probes read it and the test says so: it skips, it does not pass.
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

// This unit's mode is its own: NDEBUG defined HERE, whatever the command line left undefined.
#ifndef NDEBUG
#define NDEBUG 1
#endif

#include <memory>
#include <new>

#include "mixed-ndebug.h"

#if defined(__GNUC__) || defined(__clang__)
#define QB_TEST_FLATTEN [[gnu::flatten]]
#elif defined(_MSC_VER) && _MSC_VER >= 1932
#define QB_TEST_FLATTEN [[msvc::flatten]]
#else
#define QB_TEST_FLATTEN
#endif

namespace datagram_mixed_ndebug_test {

QB_TEST_FLATTEN builder_t *
release_unit_makes(Writer &writer, slot_t &slot) {
    return ::new (static_cast<void *>(slot.octets)) auto(static_cast<base_t &>(writer).publish());
}

QB_TEST_FLATTEN void
release_unit_ends(builder_t &builder) noexcept {
    std::destroy_at(&builder);
}

bool
release_unit_has_ndebug() noexcept {
#ifdef NDEBUG
    return true;
#else
    return false;
#endif
}

} // namespace datagram_mixed_ndebug_test
