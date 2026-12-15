/**
 * @file qb/uuid.h
 * @brief Universally Unique Identifier (UUID) support
 *
 * This file provides a wrapper around the third-party UUID library,
 * offering type aliases and utility functions for generating and
 * manipulating UUIDs (RFC 4122). UUIDs are 128-bit identifiers
 * designed to be unique across space and time, suitable for
 * distributed systems without central coordination.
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
 * @ingroup MiscUtils
 */

#ifndef QB_UUID_H
#define QB_UUID_H

// g++ 16 (16.2.0, not g++ 14) reads sha1::process_byte()'s store, inlined into get_digest(), as one past m_block, the
// member hiding that its index is in [0, 63] at every entry; here, not in the vendored file, which records no local
// change, and for a consumer's own unit too, which meets it with qb's headers as SYSTEM (Huly QB-1284).
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wstringop-overflow"
#endif
#include <qb/vendor/uuid/include/uuid.h>
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
// Documented entry point: `qb::generate_random_uuid()` is defined in libqb-io, so a translation
// unit may reach the archive through this header alone. Carrying the link-time ABI contract here
// keeps the property "every top-level qb/*.h entry point fingerprints its configuration" true
// without exceptions to explain.
#include <qb/utility/abi.h>

namespace qb {
/**
 * @brief UUID type alias for the underlying implementation
 *
 * This type represents a 128-bit universally unique identifier
 * as defined in RFC 4122. The implementation is provided by
 * the third-party uuids library.
 */
using uuid = ::uuids::uuid;

/**
 * @brief Generates a random (version 4) UUID
 *
 * Creates a new randomly generated UUID using a high-quality
 * random number generator. This function produces UUIDs that are
 * suitable for most distributed applications where uniqueness
 * is required without central coordination.
 *
 * @return A new randomly generated UUID
 */
uuid generate_random_uuid();

} // namespace qb

#endif // QB_UUID_H
