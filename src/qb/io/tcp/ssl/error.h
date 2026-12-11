/**
 * @file qb/io/tcp/ssl/error.h
 * @brief The errors a TLS connection ends with: its stream cut, and OpenSSL's own.
 *
 * A TLS failure is TOLD in `event::disconnected` -- `error_code` and `message` --, never a clean end (Huly QB-1284,
 * review X-SEAMS-J): a handshake that fails (certificate verification, an alert), a TLS error after it, and a stream
 * that ended without the peer's `close_notify`. Boost.Asio's precedent, its names kept: `stream_truncated` in a
 * category of its own (`boost::asio::ssl::error`), OpenSSL's errors in another whose value is OpenSSL's packed error
 * code. qb-io tells; the protocol above decides: a truncation is an error OpenSSL 3 reports itself unless an
 * application sets `SSL_OP_IGNORE_UNEXPECTED_EOF` -- what curl and nginx set, tolerating it --, and RFC 9112 section
 * 9.8 makes a close-delimited HTTP response complete only after a valid closure alert.
 *
 * No OpenSSL here, and nothing of qb's configuration: a protocol compares `event.error_code` with
 * `qb::io::ssl::error::stream_truncated` in a build without TLS too. The two categories are qb-io's own objects, never
 * destroyed: a category is compared by address, and a process links qb-io once -- a static qb-io linked into two of its
 * modules holds two of each, and an error of one compares unequal to the other's.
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
 * @ingroup SSL
 */

#ifndef QB_IO_TCP_SSL_ERROR_H_
#define QB_IO_TCP_SSL_ERROR_H_

#include <system_error>
#include <type_traits>
#include <qb/utility/build_macros.h>

namespace qb::io::ssl {

/**
 * @brief The errors of a TLS stream that are not OpenSSL's own, in the category "qb.ssl.stream": Boost.Asio's three
 *        (`boost::asio::ssl::error::stream_errors`, their values) and qb's own `handshake_not_completed`.
 * @details Scoped, as `std::errc` and `std::io_errc` are: compared with an `std::error_code` --
 *          `event.error_code == qb::io::ssl::error::stream_truncated` --, never with an `int`, where it would compare
 *          a reason code with 1 and compile.
 * @ingroup SSL
 */
enum class error : int {
    /// The stream ended without the peer's `close_notify`: a TCP end that cut it, which OpenSSL reports as "unexpected eof
    /// while reading" (`SSL_R_UNEXPECTED_EOF_WHILE_READING`). The octets before it are whole; whether what they carried
    /// is complete is the protocol's to decide -- a length it framed, or, for a close-delimited message, an error.
    stream_truncated = 1,
    /// OpenSSL reported a system error (`SSL_ERROR_SYSCALL`) with no system error set and nothing on its error queue.
    unspecified_system_error = 2,
    /// `SSL_get_error()` answered what qb does not handle: a call OpenSSL suspended for a callback qb never resumes
    /// (`SSL_ERROR_WANT_X509_LOOKUP`, `WANT_CLIENT_HELLO_CB`, `WANT_RETRY_VERIFY`, `WANT_ASYNC`, `WANT_ASYNC_JOB`), or a
    /// value a later OpenSSL adds -- in the handshake, a read or a write. The message names the answer.
    unexpected_result = 3,
    /// The peer ended the stream properly -- its `close_notify`, or its FIN where the application set
    /// `SSL_OP_IGNORE_UNEXPECTED_EOF` -- before the handshake completed: never a clean end. The message says which.
    handshake_not_completed = 4,
    /// The TLS setup was refused before any handshake (since 3.4, review X-SEAMS-L): the socket's `ssl::Context` is not
    /// usable -- a configuration step failed, and the socket fails closed --, or OpenSSL refused the session object or a
    /// pending setting with no reason queued (one queued is the record itself, in "qb.ssl"). The message says which.
    /// Appended: 1 to 4 keep their numbers.
    setup_failed = 5
};

/// The thread's last socket error a TLS call leaves when it records the failure it met (`tcp::ssl::socket::tls_failure()`):
/// `std::errc::protocol_error` -- EPROTO; on Windows the C runtime's 134, a value no Winsock call answers (its codes
/// begin at 10000) --, never 0 and never one the io layer reads as "try again". Where the io object keeps a call's own
/// error, this one is told as the transport's failure (`async::detail::disconnected_of`); with no failure recorded, as
/// `std::errc::protocol_error` in `std::generic_category()`.
inline constexpr int failure_marker = static_cast<int>(std::errc::protocol_error);

/// The category of `error`, named "qb.ssl.stream".
[[nodiscard]] QB_API std::error_category const &stream_category() noexcept;

/// OpenSSL's errors: the value is OpenSSL's packed error code (`ERR_get_error()`, as an `int`), the message its reason
/// ("certificate verify failed") while OpenSSL is up, "qb.ssl error <code>" after OpenSSL 3's own teardown (and for a code
/// with no reason). Named "qb.ssl". The two category objects and their names are usable at any time; never destroyed.
[[nodiscard]] QB_API std::error_category const &openssl_category() noexcept;

namespace detail {
/// OpenSSL tore itself down (since 3.4, review X-SEAMS-L, d3): on OpenSSL 3 its exit handler -- or an `OPENSSL_cleanup()`
/// the application called -- frees the error strings and their lock, and from there "qb.ssl"'s `message()` and
/// `tls_failure_message()` answer qb's own text with the code instead of OpenSSL's reason. Set by a handler qb-io
/// registers with `OPENSSL_atexit()` where it initializes OpenSSL; OpenSSL 4 has no such function, and tears nothing
/// down at exit: never set there. One immortal atomic flag.
[[nodiscard]] QB_API bool openssl_torn_down() noexcept;
/// The handler: sets the flag. Called by OpenSSL, inside its teardown.
QB_API void mark_openssl_torn_down() noexcept;
} // namespace detail

/// `std::error_code` from an `error` value: what `event.error_code == qb::io::ssl::error::stream_truncated` compares with.
[[nodiscard]] inline std::error_code
make_error_code(error e) noexcept {
    return {static_cast<int>(e), stream_category()};
}

} // namespace qb::io::ssl

template <>
struct std::is_error_code_enum<qb::io::ssl::error> : std::true_type {};

#endif // QB_IO_TCP_SSL_ERROR_H_
