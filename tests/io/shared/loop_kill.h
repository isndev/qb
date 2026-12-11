/**
 * @file qb/tests/io/shared/loop_kill.h
 * @brief The event loop's kill of a watcher, planted as the loop makes it (Huly QB-1284).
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

#ifndef QB_IO_TEST_LOOP_KILL_H
#define QB_IO_TEST_LOOP_KILL_H

#include <qb/io/async.h>

namespace qb::io::test {

/// The loop's kill, both of its steps as `fd_kill()` makes them (src/qb/ev/ev.c): the watcher STOPPED, then EV_ERROR,
/// EV_READ and EV_WRITE fed to it -- what a backend that cannot watch a descriptor still valid does (epoll's watch limit
/// or ENOMEM, kqueue's registration error, select or poll out of memory). A plant that only feeds the bits leaves the
/// watcher active: a handler that takes the kill for readiness and waits again would be heard again, the loop's would not.
template <typename Watcher>
inline void
plant_the_loops_kill(Watcher &watcher) noexcept {
    watcher.stop();
    watcher.feed_event(EV_ERROR | EV_READ | EV_WRITE);
}

} // namespace qb::io::test

#endif // QB_IO_TEST_LOOP_KILL_H
