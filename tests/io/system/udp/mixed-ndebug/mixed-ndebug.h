/**
 * @file qb/tests/io/system/udp/mixed-ndebug/mixed-ndebug.h
 * @brief What the two units of datagram-mixed-ndebug.cpp's program share: ONE datagram object type, and the builders
 *        each unit makes, feeds or ends for the other (Huly QB-1284, rounds 16 and 17).
 *
 * The program is one whose translation units DISAGREE on NDEBUG -- a Release library and a Debug application, or the
 * reverse: a configuration qb supports, since NDEBUG changes no layout. `debug-unit.cpp` is compiled WITHOUT NDEBUG,
 * whatever the build tree's mode: its members of the builder keep and check the pass a builder began in, and it
 * stands first in the link. `release-unit.cpp` is compiled WITH NDEBUG and optimized, its two functions
 * flattened where the compiler can: its constructor keeps nothing, its destructor forgets nothing. Each function
 * below is a STRONG symbol of its unit, so which unit makes, feeds or ends a builder is the caller's choice, never
 * the linker's -- what the linker chooses is which copy of the builder's own (weak) members each unit's code calls
 * when it did not inline them, and the test's probes read that before they trust the witness.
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

#ifndef QB_TESTS_IO_SYSTEM_UDP_MIXED_NDEBUG_H
#define QB_TESTS_IO_SYSTEM_UDP_MIXED_NDEBUG_H

#include <string_view>
#include <utility>

#include <qb/io/async.h>
#include <qb/io/transport/udp.h>

namespace datagram_mixed_ndebug_test {

/// A write-only datagram object: `async::output` on `transport::udp`.
class Writer
    : public qb::io::async::output<Writer>
    , public qb::io::transport::udp {
public:
    ~Writer() {
        this->_async_event.stop(); // before transport::udp, a later base, closes the socket
    }
    void
    on(qb::io::async::event::disconnected &&) {}
};

using base_t    = qb::io::async::output<Writer>;
using builder_t = decltype(std::declval<base_t &>().publish());

/// Storage for ONE builder: an address the caller chooses, so that two builders may be made at the same one.
struct slot_t {
    alignas(builder_t) unsigned char octets[sizeof(builder_t)];
};

// debug-unit.cpp: compiled WITHOUT NDEBUG.
/// A builder made at `slot` by this unit's constructor, which keeps the pass it begins in and marks it.
builder_t *debug_unit_makes(Writer &writer, slot_t &slot);
/// One operand fed through this unit's `operator<<`, which checks a builder that is marked.
void debug_unit_feeds(builder_t &builder, std::string_view operand);
bool debug_unit_has_ndebug() noexcept;

// release-unit.cpp: compiled WITH NDEBUG.
/// A builder made at `slot` by this unit's constructor, which keeps nothing, drops nothing, and clears the mark.
builder_t *release_unit_makes(Writer &writer, slot_t &slot);
/// A builder ended by this unit's destructor, which forgets nothing.
void release_unit_ends(builder_t &builder) noexcept;
bool release_unit_has_ndebug() noexcept;

} // namespace datagram_mixed_ndebug_test

#endif // QB_TESTS_IO_SYSTEM_UDP_MIXED_NDEBUG_H
