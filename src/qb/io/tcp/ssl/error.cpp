/**
 * @file qb/io/tcp/ssl/error.cpp
 * @brief The two categories of `qb/io/tcp/ssl/error.h`: defined once, in qb-io, with or without TLS.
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

#include <concepts>
#include <string>
#include "error.h"
#ifdef QB_HAS_SSL
#include <openssl/crypto.h> // OPENSSL_init_crypto(): asked whether the strings are there
#include <openssl/err.h>
#endif

namespace qb::io::ssl {

// Whether OpenSSL's error strings are there to read (Huly QB-1284): OpenSSL itself is asked, as its manual says to --
// once OPENSSL_cleanup() deinitialized the library, OPENSSL_init_crypto() fails and "error strings will not be
// available, only an error code" (OPENSSL_init_crypto(3) of 3.5 and 4.1). Measured at every stage of a teardown on
// 3.5.10 and 4.1.1 (the answer and a read of a reason): 1 with the strings there -- up; on OpenSSL 4 also after an
// explicit cleanup, which only asks for the deinitialization, and at exit, where its destructor does nothing unless
// asked --; 0 exactly where they are gone -- on OpenSSL 3 after a cleanup and after its exit handler, on OpenSSL 4 after
// a cleanup that its destructor then made; the call itself reads nothing freed at any stage (ASan). Asked once torn down,
// OpenSSL raises ERR_R_INIT_FAIL: measured on both, 1000 calls on the thread that tore it down and on a thread born
// after allocate nothing (every malloc zone's blocks and bytes in use unchanged) and queue nothing (ERR_peek_error() 0):
// the raise finds no error state of the thread to write. This reader registers nothing with OpenSSL: an OPENSSL_atexit()
// handler pins a module that carries qb-io, loaded with dlopen(), in memory for good on OpenSSL 3. An ssl::Context
// registers one ex-data index for the life of the process (context.cpp), as in 3.3.0: unloading an image that built one
// stays unsupported.
namespace detail {
namespace {
[[maybe_unused]] bool // unused without SSL: its readers, "qb.ssl"'s message and a socket's string, are built with it
openssl_strings_available() noexcept {
#ifdef QB_HAS_SSL
    return OPENSSL_init_crypto(0, nullptr) == 1;
#else
    return false;
#endif
}
} // namespace
} // namespace detail

namespace {

class stream_category_t final : public std::error_category {
public:
    [[nodiscard]] const char *
    name() const noexcept override {
        return "qb.ssl.stream";
    }

    [[nodiscard]] std::string
    message(int value) const override {
        switch (static_cast<error>(value)) {
            case error::stream_truncated:
                return "stream truncated";
            case error::unspecified_system_error:
                return "unspecified system error";
            case error::unexpected_result:
                return "unexpected result";
            case error::handshake_not_completed:
                return "handshake not completed";
            case error::setup_failed:
                return "the TLS setup was refused before any handshake";
        }
        return "qb.ssl.stream error";
    }
};

class openssl_category_t final : public std::error_category {
public:
    [[nodiscard]] const char *
    name() const noexcept override {
        return "qb.ssl";
    }

    // OpenSSL's reason, as Boost.Asio's "asio.ssl" says it. The value is the packed code as an `int`: widened back
    // through `unsigned int`, never sign-extended into the bits OpenSSL 3 reads as its system flag.
    [[nodiscard]] std::string
    message([[maybe_unused]] int value) const override {
#ifdef QB_HAS_SSL
        const auto code = static_cast<unsigned long>(static_cast<unsigned int>(value));
        if (detail::openssl_strings_available()) // OpenSSL's reason while its strings are there: asked of OpenSSL
            if (const char *reason = ERR_reason_error_string(code))
                return reason;
#endif
        return "qb.ssl error " + std::to_string(value);
    }
};

/// A category that is never destroyed, as the standard libraries hold theirs (libc++'s `system_category()` and
/// libstdc++'s are a union around the category whose destructor does nothing): the object and its name are usable from any
/// static's constructor or destructor, at any time before or after `main()`, and it allocates nothing (review X-SEAMS-K,
/// d5); a "qb.ssl" message is OpenSSL's reason while its strings are there, qb's text with the code once OpenSSL says
/// they are gone (`detail::openssl_strings_available()`: OPENSSL_init_crypto() asked, Huly QB-1284). Constant-
/// initialized where `std::error_category`'s constructor is `constexpr` (libstdc++, libc++); MSVC's records the
/// object's address in it, and builds it at the first call, once.
template <typename Category>
union immortal {
    Category category;

    constexpr immortal() noexcept
        : category() {}
    ~immortal() {}
};

// The enumeration is scoped: an `int` -- `event.reason` -- does not compare with one of its values, where an unscoped
// one compared a reason code with 1, silently; an `std::error_code` does (the pilot's decision 9).
template <typename A, typename B>
concept compares = requires(A const &a, B const &b) {
    { a == b } -> std::convertible_to<bool>;
};
static_assert(!compares<int, decltype(error::stream_truncated)>, "qb::io::ssl::error must be a scoped enumeration");
static_assert(compares<std::error_code, decltype(error::stream_truncated)>, "an std::error_code must compare with its values");

} // namespace

std::error_category const &
stream_category() noexcept {
    static immortal<stream_category_t> instance;
    return instance.category;
}

std::error_category const &
openssl_category() noexcept {
    static immortal<openssl_category_t> instance;
    return instance.category;
}

} // namespace qb::io::ssl
