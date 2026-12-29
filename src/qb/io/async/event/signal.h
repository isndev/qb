/**
 * @file qb/io/async/event/signal.h
 * @brief System signal event handler for asynchronous I/O.
 *
 * This file defines the signal event structure which is used to handle
 * system signals (like SIGINT, SIGTERM, etc.) in an asynchronous manner.
 * It wraps libev's signal watcher functionality (`ev::sig`).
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

#ifndef QB_IO_ASYNC_EVENT_SIGNAL_H
#define QB_IO_ASYNC_EVENT_SIGNAL_H

#include "base.h"

namespace qb::io::async::event {

/**
 * @struct signal
 * @ingroup AsyncEvent
 * @brief Event for handling system signals asynchronously.
 *
 * This template class extends `qb::io::async::event::base<ev::sig>` and thus wraps an `ev::sig`
 * watcher from libev. It is used to watch for specific system signals (e.g., SIGINT, SIGTERM)
 * and trigger callbacks when they occur. The signal to watch is typically specified as a
 * template parameter.
 *
 * @tparam _SIG The signal number to watch (e.g., `SIGINT`, `SIGTERM`).
 *              If `-1` (the default for the specialized version), the signal number must be set
 *              dynamically using the `set()` method of the underlying `ev::sig` watcher.
 *
 * Usage Example:
 * @code
 * #include <csignal> // For SIGINT
 *
 * // `base` registers the watcher with this thread's event loop, and unregisters it with the object
 * class InterruptHandler : public qb::io::async::base<InterruptHandler, qb::io::async::event::signal<SIGINT>> {
 * public:
 *   InterruptHandler() {
 *     this->_async_event.start();
 *   }
 *
 *   void on(qb::io::async::event::signal<SIGINT> const &event) {
 *     QB_LOG_INFO("SIGINT (" << event.signum << ") received, shutting down gracefully...");
 *     qb::io::async::break_parent(); // Ends the run() of main()
 *   }
 * };
 *
 * // A signal chosen at run time: `signal<>`, whose watcher is given its number as it starts
 * class SignalHandler : public qb::io::async::base<SignalHandler, qb::io::async::event::signal<>> {
 * public:
 *   explicit SignalHandler(int signum) {
 *     this->_async_event.start(signum);
 *   }
 *
 *   void on(qb::io::async::event::signal<> const &event) {
 *     QB_LOG_INFO("Signal " << event.signum << " received");
 *   }
 * };
 *
 * int main() {
 *   InterruptHandler handler;
 *   qb::io::async::run(); // Until the handler ends it. An actor overrides on(qb::SignalEvent const &) instead
 * }
 * @endcode
 */
template <int _SIG = -1>
struct signal : public base<ev::sig> {
    using base_t = base<ev::sig>; /**< Base type alias for `base<ev::sig>`. */

    /**
     * @brief Constructor.
     *
     * Creates a signal watcher for the specified signal number (if provided as template argument).
     * @param loop Reference to the libev event loop (`ev::loop_ref`) this watcher will be associated with.
     */
    explicit signal(ev::loop_ref loop) noexcept
        : base_t(loop) {
        if constexpr (_SIG != -1) {
            this->set(_SIG); // `this->` is needed here for dependent name in template
        }
    }
};

/**
 * @struct signal<-1>
 * @ingroup AsyncEvent
 * @brief Specialization for dynamic signal specification.
 *
 * This specialization of `qb::io::async::event::signal` allows the signal number
 * to be specified dynamically at runtime using the `set()` method of the underlying
 * `ev::sig` watcher, rather than at compile time via a template argument.
 */
template <>
struct signal<-1> : public base<ev::sig> {
    using base_t = base<ev::sig>; /**< Base type alias for `base<ev::sig>`. */

    /**
     * @brief Constructor.
     *
     * Creates a signal watcher without initializing the signal number.
     * The signal must be set later using the `set(int signum)` method of the `ev::sig` watcher.
     * @param loop Reference to the libev event loop (`ev::loop_ref`) this watcher will be associated with.
     */
    explicit signal(ev::loop_ref loop) noexcept
        : base_t(loop) {}
};

} // namespace qb::io::async::event

#endif // QB_IO_ASYNC_EVENT_SIGNAL_H
