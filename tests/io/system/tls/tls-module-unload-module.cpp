/**
 * @file qb/tests/io/system/tls/tls-module-unload-module.cpp
 * @brief The module tls-module-unload loads: qb-io linked in, OpenSSL initialized by qb-io's own initializer when the
 * module is loaded, a "qb.ssl" message read through it (Huly QB-1284).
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

#include <cstdio>
#include <string>

#include <qb/io/tcp/ssl/error.h>

/// Reads "certificate verify failed" through the module's own copy of qb-io, and says it.
extern "C" __attribute__((visibility("default"))) void
qb_test_module_read_a_message() {
    const std::string message = qb::io::ssl::openssl_category().message(167772294);
    std::fprintf(stderr, "[module] qb.ssl \"%s\"\n", message.c_str());
    std::fflush(stderr);
}
