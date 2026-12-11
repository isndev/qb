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

#include <atomic>
#include <concepts>
#include <string>
#include "error.h"
#ifdef QB_HAS_SSL
#include <openssl/err.h>
#endif

namespace qb::io::ssl {

// OpenSSL tore itself down (Huly QB-1284): on OpenSSL 3 its exit handler -- or an `OPENSSL_cleanup()` the application
// called -- frees the error strings and their lock; from there a "qb.ssl" message is qb's own text with the code. Set by
// the handler init.cpp registers with `OPENSSL_atexit()` (OpenSSL 4 has none: never set there). Internal to qb-io, which
// is ONE translation unit (io.cpp includes this file before init.cpp): no declaration in a header, no export.
namespace detail {
namespace {
constinit std::atomic<bool> openssl_teardown_seen{false}; // immortal: constant-initialized, trivially destroyed

[[maybe_unused]] bool // unused without SSL: its one reader, "qb.ssl"'s message, is built with it
openssl_torn_down() noexcept {
    return openssl_teardown_seen.load(std::memory_order_acquire);
}

[[maybe_unused]] void // unused on OpenSSL 4, where no handler is registered
mark_openssl_torn_down() noexcept {
    openssl_teardown_seen.store(true, std::memory_order_release);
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
        if (!detail::openssl_torn_down()) // OpenSSL's reason while it is up: its strings are freed by its teardown
            if (const char *reason = ERR_reason_error_string(code))
                return reason;
#endif
        return "qb.ssl error " + std::to_string(value);
    }
};

/// A category that is never destroyed, as the standard libraries hold theirs (libc++'s `system_category()` and
/// libstdc++'s are a union around the category whose destructor does nothing): the object and its name are usable from any
/// static's constructor or destructor, at any time before or after `main()`, and it allocates nothing (review X-SEAMS-K,
/// d5); a "qb.ssl" message is OpenSSL's reason while OpenSSL is up, qb's text with the code after OpenSSL 3's teardown
/// (`detail::openssl_torn_down()`, review X-SEAMS-L, d3), OpenSSL's on OpenSSL 4, which tears nothing down. Constant-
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
