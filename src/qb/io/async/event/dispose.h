/**
 * @file qb/io/async/event/dispose.h
 * @brief Resource disposal event for asynchronous I/O components.
 *
 * This file defines the dispose event structure which is triggered
 * before an I/O object is destroyed. It allows derived classes to
 * perform cleanup operations by implementing the `void on(dispose &&)` method.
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
 * @ingroup AsyncEvent
 */

#ifndef QB_IO_ASYNC_EVENT_DISPOSE_H
#define QB_IO_ASYNC_EVENT_DISPOSE_H

namespace qb::io::async::event {

/**
 * @struct dispose
 * @ingroup AsyncEvent
 * @brief Event triggered just before an asynchronous I/O object is destroyed or cleaned up.
 *
 * This event is passed to the derived class's `on(qb::io::async::event::dispose&&)` method
 * as a final opportunity to perform cleanup operations before the I/O object and its
 * associated resources (like event watchers) are released. This is typically part of the
 * `dispose()` method in base classes like `qb::io::async::io`.
 *
 * @note **Actor Lifecycle Integration:** When used within a `qb::Actor`, this event is triggered
 *       during the I/O component's cleanup phase, which occurs before the actor's destructor.
 *       This allows actors to perform final cleanup of I/O-related resources. The sequence is:
 *       1. `on(event::disconnected&&)` is called (if connection was active)
 *       2. The watcher is stopped and the transport ended: closed when the peer's EOF or a socket error ended it;
 *          when this side ended a stream connection, given to the loop, which closes it after the peer -- at once
 *          with a linger() of zero or after a size guard (Huly QB-1270); a listening or a datagram socket is kept
 *       3. `on(event::dispose&&)` is called (final cleanup hook; closing the transport here is safe,
 *          and a no-op when it is closed already)
 *       4. I/O component destructor runs (unregisters from listener)
 *       5. Actor destructor runs (if actor is being destroyed)
 *
 *       Only a standalone object -- not a server's session, which its server tears down -- gets
 *       this event. Step 2 is the descriptor-backed bases' (`input<>`, `output<>`, `io<>`): a QUIC
 *       stream (`buffered_io<>`) has no socket of its own to end.
 *
 * Usage Example:
 * @code
 * class MyClientActor : public qb::Actor, public qb::io::use<MyClientActor>::tcp::client<> {
 * public:
 *   // ... protocol definition and on(message) handler ...
 *   qb::io::async::task<bool> onInit() override {
 *     // Not for `disconnected` and `dispose`: the I/O base calls their on() itself
 *     registerEvent<qb::KillEvent>(*this);
 *     // ... start connection ...
 *     co_return true;
 *   }
 *
 *   void on(qb::io::async::event::disconnected const& event) {
 *     QB_LOG_INFO("Connection lost: " << event.error_code.message());
 *     // Optionally attempt reconnection or notify other actors
 *   }
 *
 *   void on(qb::io::async::event::dispose &&) {
 *     QB_LOG_INFO("I/O component disposing: cleaning up custom resources.");
 *     // Perform final cleanup operations specific to MyClientActor
 *     // Note: the I/O component's destructor handles listener unregistration.
 *   }
 *
 *   void on(qb::KillEvent const&) {
 *     this->disconnect_now(); // Both handlers run here; disconnect() defers them, and the actor would be gone
 *     kill(); // Signal framework to proceed with termination
 *   }
 * };
 * @endcode
 */
struct dispose {};

} // namespace qb::io::async::event

#endif // QB_IO_ASYNC_EVENT_DISPOSE_H
