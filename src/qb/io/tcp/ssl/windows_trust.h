/**
 * @file qb/io/tcp/ssl/windows_trust.h
 * @brief The authorities a verifying TLS end trusts when the program names none, on Windows those of Windows too
 *
 * Private to qb-io: the TLS socket, `ssl::Context` and the QUIC client call it. It is not installed.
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

#ifndef QB_IO_TCP_SSL_WINDOWS_TRUST_H_
#define QB_IO_TCP_SSL_WINDOWS_TRUST_H_

#include <filesystem>

#include "openssl_required.h"

namespace qb::io::ssl::detail {

/**
 * @brief SSL_CTX_set_default_verify_paths(), and on Windows the authorities Windows trusts besides.
 * @details OpenSSL's default locations are a file and a directory under its prefix, or those `SSL_CERT_FILE` and
 *          `SSL_CERT_DIR` name. An installation on Windows has neither, which OpenSSL calls a success: nothing was
 *          trusted there, and every public server refused (Huly QB-1284).
 *
 *          On Windows @p ctx is also given a search for the issuer that OpenSSL's own does not find. The rule: no
 *          authority is trusted that Windows would refuse for that role at that date. Windows judges the peer's chain,
 *          and OpenSSL is given the root it ends at, out of Windows' store ROOT; OpenSSL then verifies the chain as
 *          any other, and keeps its own error codes. In windows_trust.cpp:
 *          - an authority @p ctx holds answers first, and Windows is then not asked;
 *          - the role is the connection's: a client asks for a TLS server, a server that verifies its clients for a
 *            TLS client;
 *          - nothing is downloaded and no revocation is checked;
 *          - an issuer or a root that is out of date adds nothing, at the date the program verifies at, today or one it
 *            set. The peer's own certificate is OpenSSL's to refuse, with its code for a date;
 *          - an answer is for one verification: a program that verifies again with the same X509_STORE_CTX has Windows
 *            asked again;
 *          - whatever fails on the way adds nothing: the peer is refused as if Windows were not there;
 *          - a peer that sent more certificates than the connection takes (SSL_get_max_cert_list()) is not shown to Windows;
 *          - only a peer is judged, never the chain OpenSSL builds for a certificate of this side.
 *
 *          Where `SSL_CERT_FILE` or `SSL_CERT_DIR` is set, Windows is not asked. A search the program gave the store
 *          itself (X509_STORE_set_get_issuer()) is left as it is.
 * @return What SSL_CTX_set_default_verify_paths() answers.
 */
#ifdef _WIN32
int load_default_trust(SSL_CTX *ctx) noexcept;
#else
inline int
load_default_trust(SSL_CTX *ctx) noexcept {
    return SSL_CTX_set_default_verify_paths(ctx);
}
#endif

/**
 * @brief SSL_CTX_load_verify_locations() for the directory @p dir, whatever alphabet its name is written in (Huly QB-1393).
 * @details OpenSSL looks for an authority in the directory as a chain needs it, and asks the C library for its file by a
 *          narrow name. On Windows that is a name of the ANSI code page: given the directory's UTF-8 it answers a success
 *          and never finds a file (measured with 3.6.3). A directory that page has a name for is given under it, as before
 *          3.4. One it has none for is read here, once: each file OpenSSL would look for there, `<hash>.<n>` a certificate
 *          and `<hash>.r<n>` a CRL, goes to @p ctx's store. A file that does not load is passed over, and a directory that
 *          cannot be read holds nothing: neither is a refusal, as OpenSSL has it.
 * @return What SSL_CTX_load_verify_locations() answers.
 * @throw std::bad_alloc and nothing else.
 */
#ifdef _WIN32
int load_trusted_directory(SSL_CTX *ctx, std::filesystem::path const &dir);
#else
inline int
load_trusted_directory(SSL_CTX *ctx, std::filesystem::path const &dir) {
    return SSL_CTX_load_verify_locations(ctx, nullptr, dir.c_str());
}
#endif

} // namespace qb::io::ssl::detail

#endif // QB_IO_TCP_SSL_WINDOWS_TRUST_H_
