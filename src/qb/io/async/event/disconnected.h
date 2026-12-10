/**
 * @file qb/io/async/event/disconnected.h
 * @brief Disconnection event for asynchronous I/O operations.
 *
 * This file defines the disconnected event structure which is triggered
 * when an I/O connection is closed or lost. The derived classes can handle
 * this event by implementing the `void on(disconnected &&)` method.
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

#ifndef QB_IO_ASYNC_EVENT_DISCONNECTED_H
#define QB_IO_ASYNC_EVENT_DISCONNECTED_H

#include <cerrno>
#include <string>
#include <cstdlib> // PROBE
#include <system_error>

namespace qb::io::async::detail {
/// PROBE (not for merge): the mutant this process runs, from QB_P13_MUTANT (0: none).
[[nodiscard]] inline int
probe_mutant() noexcept {
    static const int which = [] {
        const char *value = std::getenv("QB_P13_MUTANT");
        return value != nullptr ? std::atoi(value) : 0;
    }();
    return which;
}
} // namespace qb::io::async::detail

namespace qb::io::async::event {

/**
 * @enum disconnect_reason
 * @ingroup AsyncEvent
 * @brief Typed enumeration of the standard disconnection reason codes used by `qb-io`.
 *
 * The underlying type is `int` so that this enum is 100% ABI-compatible with the
 * historical `int reason` field carried by `disconnected`: callers may still pass raw
 * integers (including application-specific positive codes) or one of these named
 * constants interchangeably. Internally, `qb-io` uses only the negative codes (reserved
 * for the framework) plus `peer_closed` and `user_initiated`.
 */
enum class disconnect_reason : int {
    peer_closed       = 0,  /**< Normal shutdown — peer closed or we closed cleanly. */
    user_initiated    = 1,  /**< Explicit `disconnect()` call from user code. */
    protocol_error    = -1, /**< Protocol marked itself `not_ok()`. */
    message_too_large = -2, /**< DoS guard: incoming message exceeded `max_message_size()`. */
    buffer_overflow   = -3, /**< DoS guard: read/write buffer exceeded configured max size. */
    handler_error     = -4, /**< An exception escaped one of the connection's handlers that qb-io dispatched --
                                 `on(message)` through its protocol, `on(pending_read)`, `on(eof)`, `on(pending_write)`,
                                 `on(eos)`, its `with_timeout`'s `on(event::timer&)`, the `on(Session&)` hook of its
                                 server: logged at WARN with its `what()`, the connection ended as if the handler had
                                 called `disconnect()` with this reason (Huly QB-1283) -- an end it made first keeps its
                                 reason. A datagram object is not ended (it serves every peer): it drops that
                                 datagram. */
};

/**
 * @struct disconnected
 * @ingroup AsyncEvent
 * @brief Event triggered when a connection is closed or lost.
 *
 * This event is passed to the derived class's `on()` method when
 * a disconnection occurs in an I/O object (e.g., a TCP session).
 * The `reason` field can contain a code indicating the cause of disconnection.
 * Additional error information is available via `error_code` and `message` fields.
 *
 * Usage Example:
 * @code
 * class MyNetworkHandler : public qb::io::async::io<MyNetworkHandler> { // Or similar base
 * public:
 *   // ... other methods ...
 *   void on(qb::io::async::event::disconnected &&event) {
 *     if (event.reason == 0 && !event.error_code) {
 *       // Normal disconnection by peer or self
 *       QB_LOG_INFO("Connection closed normally.");
 *     } else {
 *       // Disconnection due to an error
 *       if (event.error_code) {
 *         QB_LOG_WARN("Connection lost: " << event.error_code.message());
 *       } else if (!event.message.empty()) {
 *         QB_LOG_WARN("Connection lost: " << event.message);
 *       } else {
 *         QB_LOG_WARN("Connection lost, reason: " << event.reason);
 *       }
 *     }
 *     // Perform cleanup, attempt reconnection, etc.
 *   }
 * };
 * @endcode
 */
struct disconnected {
    int reason = 0; /**< Reason code for the disconnection. Common values:
                     * - `0`: Normal shutdown (peer closed connection or graceful disconnect)
                     * - `1`: User-initiated disconnect (default when calling `disconnect()`)
                     * - `> 0`: Reserved for application-specific use (e.g., `qbm-http` uses 0-5 for its
                     *   `DisconnectedReason` enum)
                     * - `-1`: Protocol error (protocol marked as invalid via `not_ok()`) - automatic from `qb-io`
                     * - `-2`: Message too large (DoS protection - message exceeded `max_message_size()`) - automatic
                     *   from `qb-io`
                     * - `-3`: Buffer size limit (DoS protection - a read with the input buffer at
                     * `max_read_buffer_size()`, or a publish past `max_write_buffer_size()`) - automatic from `qb-io`
                     * - `-4`: Handler error (an exception escaped one of the object's handlers that `qb-io` dispatched;
                     * logged with its `what()`, Huly QB-1283) - automatic from `qb-io`
                     * Negative values are reserved for automatic error codes generated by `qb-io`.
                     * Positive values (> 0) can be used by applications (like `qbm-http`) for their own reason codes.
                     * Non-zero positive values often correspond to application-specific or system error codes (errno)
                     * if the disconnection was due to an error detected by the underlying transport or OS. */

    std::error_code error_code{}; /**< The error of the call that ended the connection: a system error (errno, a socket
                                   * error), or over TLS a failure TLS recorded -- `qb::io::ssl::error::stream_truncated`
                                   * or OpenSSL's code (`tcp/ssl/error.h`). Empty for a clean end (Huly QB-1284). */

    std::string message{}; /**< OpenSSL's reason for a TLS failure ("certificate verify failed: ..."), or a context
                            * the code gave. Empty if no message is available. */

    /**
     * @brief Creates a disconnected event with system error information.
     * @param reason_code The reason code for disconnection.
     * @param system_error The system error code (from errno or socket errors).
     * @param error_message Optional human-readable error message.
     * @return A disconnected event with error information populated.
     */
    static disconnected
    with_error(int reason_code, int system_error, std::string const &error_message = {}) {
        disconnected evt;
        evt.reason = reason_code;
        if (system_error != 0) {
            evt.error_code = std::error_code(system_error, std::system_category());
        }
        if (!error_message.empty()) {
            evt.message = error_message;
        }
        return evt;
    }

    /**
     * @brief Creates a disconnected event with system error information from errno.
     * @param reason_code The reason code for disconnection.
     * @param error_message Optional human-readable error message.
     * @return A disconnected event with error information populated.
     */
    static disconnected
    with_system_error(int reason_code, std::string const &error_message = {}) {
        return with_error(reason_code, errno, error_message);
    }
};

} // namespace qb::io::async::event

#endif // QB_IO_ASYNC_EVENT_DISCONNECTED_H
