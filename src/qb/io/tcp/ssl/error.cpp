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

#include <string>
#include "error.h"
#ifdef QB_HAS_SSL
#include <openssl/err.h>
#endif

namespace qb::io::ssl::error {

namespace {

class stream_category_t final : public std::error_category {
public:
    [[nodiscard]] const char *
    name() const noexcept override {
        return "qb.ssl.stream";
    }

    [[nodiscard]] std::string
    message(int value) const override {
        switch (value) {
            case stream_truncated:
                return "stream truncated";
            case unspecified_system_error:
                return "unspecified system error";
            default:
                return "qb.ssl.stream error";
        }
    }
};

class ssl_category_t final : public std::error_category {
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
        if (const char *reason = ERR_reason_error_string(code))
            return reason;
#endif
        return "qb.ssl error";
    }
};

} // namespace

std::error_category const &
get_stream_category() noexcept {
    static const stream_category_t instance;
    return instance;
}

std::error_category const &
get_ssl_category() noexcept {
    static const ssl_category_t instance;
    return instance;
}

} // namespace qb::io::ssl::error
