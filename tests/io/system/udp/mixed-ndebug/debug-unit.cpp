/**
 * @file qb/tests/io/system/udp/mixed-ndebug/debug-unit.cpp
 * @brief The unit of datagram-mixed-ndebug.cpp's program compiled WITHOUT NDEBUG, whatever the build tree defines: it
 *        undefines it itself, before its first header. Every member of the builder it uses is a build without
 *        NDEBUG's here -- a constructor that keeps its pass, an `operator<<` that checks it (Huly QB-1284, rounds 16
 *        and 17). First in the link: what another unit leaves out of line is this unit's.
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

// This unit's mode is its own: NDEBUG undefined HERE, whatever the command line defined. (An option that undefines
// what another option defined is a warning of MSVC's command line, D9025: the source says it instead.)
#undef NDEBUG

#include <new>
#include <string_view>

#include "mixed-ndebug.h"

namespace datagram_mixed_ndebug_test {

builder_t *
debug_unit_makes(Writer &writer, slot_t &slot) {
    return ::new (static_cast<void *>(slot.octets)) auto(static_cast<base_t &>(writer).publish());
}

void
debug_unit_feeds(builder_t &builder, std::string_view operand) {
    builder << operand;
}

bool
debug_unit_has_ndebug() noexcept {
#ifdef NDEBUG
    return true;
#else
    return false;
#endif
}

} // namespace datagram_mixed_ndebug_test
