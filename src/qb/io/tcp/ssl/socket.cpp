/**
 * @file qb/io/tcp/ssl/socket.cpp
 * @brief Implementation of SSL/TLS socket functionality
 *
 * This file contains the implementation of secure socket operations using SSL/TLS
 * in the QB framework. It provides encrypted communication channels over TCP,
 * including certificate validation, secure handshake operations, and encrypted
 * data transmission.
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
 * @ingroup IO
 */

#include <limits>
#include <qb/io/async/lingering_close.h>
#include <qb/io/system/file.h>        // qb::io::sys::resolve_resource (working-dir-independent paths)
#include <qb/io/system/path_octets.h> // qb::detail::utf8_name
#include <qb/io/tcp/ssl/socket.h>
#include <qb/io/tcp/ssl/windows_trust.h>
#include <qb/io/crypto.h>   // qb::detail::openssl_error_scope
#include <qb/system/time.h> // qb::safe_timegm (portable UTC tm->time_t)
#include <openssl/err.h>    // For error handling
#include <openssl/x509v3.h> // For advanced certificate properties and OCSP, SANs
#include <openssl/dh.h>     // For Diffie-Hellman parameters
#include <openssl/bn.h>     // For BIGNUM, needed for DH parameters file loading if not using PEM_read_bio_DHparams
#include <openssl/asn1.h>   // For ASN1_INTEGER, ASN1_TIME
#include <atomic>
#include <fstream> // For reading DH parameters file if needed
#include <ctime>
#include <vector>
#include <string_view>

namespace {

time_t
utc_tm_to_time_t(struct tm *tm_utc) {
    // Portable UTC tm -> time_t. _mkgmtime rejects pre-1970 on Windows; qb's
    // pure-integer version is exact on every platform (matters for X.509 dates).
    return qb::safe_timegm(*tm_utc);
}

} // namespace

// Helper function to convert ASN1_TIME to time_t
static time_t
asn1_time_to_time_t(const ASN1_TIME *time) {
    if (!time)
        return 0;

    struct tm t{};
    if (ASN1_TIME_to_tm(time, &t) != 1)
        return 0;
    return utc_tm_to_time_t(&t);
}
static std::size_t asn1_string_length(const ASN1_STRING *s); // ASN1_STRING_length() is deprecated from OpenSSL 4.1: see the end of the file
// An octet as two hexadecimal digits. Into a string, never through a stream: a stream keeps a refused allocation to
// itself, and the text comes out cut short as if it were whole (Huly QB-1284).
static void
append_hex(std::string &text, const unsigned char octet) {
    constexpr std::string_view digits = "0123456789abcdef";
    text += digits[octet >> 4];
    text += digits[octet & 0x0F];
}
// Helper to convert ASN1_INTEGER to hex string
static std::string
asn1_integer_to_hex_string(const ASN1_INTEGER *bs) {
    std::string text;
    if (!bs)
        return text;
    const unsigned char *data = ASN1_STRING_get0_data(bs); // ASN1_STRING is opaque from OpenSSL 4.0: accessors only
    for (std::size_t i = 0, length = asn1_string_length(bs); i < length; ++i)
        append_hex(text, data[i]);
    return text;
}

namespace qb::io::ssl {

namespace {

/// attach_socket(), the attach itself made by `attach`, which answers what SSL_set_fd() does: called where there is one to make.
template <typename Attach>
bool
attach_unless_attached(SSL *const ssl, ::socket_type const native_socket, Attach const attach) {
    if (!ssl || native_socket == static_cast<::socket_type>(-1))
        return false;

    SSL_set_mode(ssl, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);

#if defined(_WIN32)
    if (native_socket > static_cast<::socket_type>((std::numeric_limits<int>::max)())) {
        WSASetLastError(WSAEINVAL);
        return false;
    }
#endif

    // Already attached to this descriptor, both ways: nothing to do. SSL_set_fd makes a new socket BIO on every call
    // and frees the one it replaces, and handshake_status() attaches on every poll until the handshake completes --
    // one BIO per poll, on the client and on the accepted server socket alike (Huly QB-1004). A session with no BIO --
    // a new client connection (setup_client_ssl lets the last one go, so a reused descriptor number is attached
    // afresh), a connection just accepted -- is not asked its descriptor: SSL_get_rfd() queues an error for it.
    const int fd = static_cast<int>(native_socket);
    if (SSL_get_rbio(ssl) != nullptr && SSL_get_wbio(ssl) != nullptr && SSL_get_rfd(ssl) == fd && SSL_get_wfd(ssl) == fd)
        return true;
    return attach(ssl, fd) == 1;
}

} // namespace

bool
attach_socket(SSL *ssl, ::socket_type native_socket) {
    return attach_unless_attached(ssl, native_socket, &SSL_set_fd);
}

namespace {

/// The owner of what this file alone makes; `qb::detail::openssl_ptr`'s for the rest.
struct tls_free {
    void
    operator()(SSL_CTX *p) const noexcept {
        SSL_CTX_free(p);
    }
    void
    operator()(GENERAL_NAMES *p) const noexcept {
        GENERAL_NAMES_free(p);
    }
};

std::string
one_line(X509_NAME const *name) {
    const qb::detail::openssl_ptr<char> line{X509_NAME_oneline(name, nullptr, 0)};
    return line ? std::string(line.get()) : std::string();
}

/// A subject alternative name, "DNS:..." or "IP:..."; empty for one of another kind.
std::string
alternative_name(GENERAL_NAME const *name) {
    // ASN1_STRING is opaque from OpenSSL 4.0: accessors only
    if (name->type == GEN_DNS) {
        const ASN1_IA5STRING *dns_name = name->d.dNSName;
        const std::size_t     dns_len  = dns_name ? asn1_string_length(dns_name) : 0;
        if (const unsigned char *dns = dns_len > 0 ? ASN1_STRING_get0_data(dns_name) : nullptr)
            return "DNS:" + std::string(reinterpret_cast<const char *>(dns), dns_len);
    } else if (name->type == GEN_IPADD) {
        const ASN1_OCTET_STRING *ip_addr = name->d.iPAddress;
        if (const unsigned char *ip = ip_addr ? ASN1_STRING_get0_data(ip_addr) : nullptr) {
            std::string text = "IP:";
            if (const std::size_t ip_length = asn1_string_length(ip_addr); ip_length == 4) { // IPv4
                for (std::size_t j = 0; j < ip_length; ++j)
                    text.append(j == 0 ? "" : ".").append(std::to_string(static_cast<int>(ip[j])));
            } else if (ip_length == 16) { // IPv6
                for (std::size_t j = 0; j < ip_length; ++j) {
                    if (j != 0 && j % 2 == 0)
                        text += ':';
                    append_hex(text, ip[j]);
                }
            }
            return text;
        }
    }
    return {};
}

/// What @p cert says of itself: the one reading of a peer's certificate and of each one of its chain.
Certificate
certificate_details(X509 *cert) {
    Certificate ret{};
    ret.subject       = one_line(X509_get_subject_name(cert));
    ret.issuer        = one_line(X509_get_issuer_name(cert));
    ret.version       = X509_get_version(cert);
    ret.serial_number = asn1_integer_to_hex_string(X509_get_serialNumber(cert));
    ret.not_before    = asn1_time_to_time_t(X509_get0_notBefore(cert));
    ret.not_after     = asn1_time_to_time_t(X509_get0_notAfter(cert));
    if (const char *algorithm = OBJ_nid2ln(X509_get_signature_nid(cert)))
        ret.signature_algorithm = algorithm;

    const std::unique_ptr<GENERAL_NAMES, tls_free> names{static_cast<GENERAL_NAMES *>(
        X509_get_ext_d2i(cert, NID_subject_alt_name, nullptr, nullptr))};
    for (int i = 0, count = names ? sk_GENERAL_NAME_num(names.get()) : 0; i < count; ++i)
        if (std::string name = alternative_name(sk_GENERAL_NAME_value(names.get(), i)); !name.empty())
            ret.subject_alternative_names.push_back(std::move(name));
    return ret;
}

} // namespace

Certificate
get_certificate(SSL *ssl) {
    const qb::detail::openssl_ptr<X509> cert{ssl ? SSL_get_peer_certificate(ssl) : nullptr};
    return cert ? certificate_details(cert.get()) : Certificate{};
}

SSL_CTX *
create_client_context(const SSL_METHOD *method) {
    return method ? SSL_CTX_new(method) : nullptr;
}

SSL_CTX *
create_server_context(const SSL_METHOD *method, std::filesystem::path cert_path, std::filesystem::path key_path) {
    // Resolve relative cert/key paths against the working directory, then the executable's
    // own directory, so a server shipped next to its certificates loads them from any cwd.
    cert_path = qb::io::sys::resolve_resource(cert_path);
    key_path  = qb::io::sys::resolve_resource(key_path);
    // Owned: a path made into a string allocates, and may be refused.
    std::unique_ptr<SSL_CTX, tls_free> ctx{method ? SSL_CTX_new(method) : nullptr};
    // The whole PEM chain, leaf first, as Context::identity loads it (Huly QB-611).
    if (!ctx || SSL_CTX_use_certificate_chain_file(ctx.get(), qb::detail::utf8_name(cert_path).c_str()) != 1
        || SSL_CTX_use_PrivateKey_file(ctx.get(), qb::detail::utf8_name(key_path).c_str(), SSL_FILETYPE_PEM) <= 0
        || SSL_CTX_check_private_key(ctx.get()) <= 0)
        return nullptr;
    return ctx.release();
}

bool
load_ca_certificates(SSL_CTX *ctx, const std::filesystem::path &ca_file_path) {
    if (!ctx || ca_file_path.empty())
        return false;
    // resolve_resource keeps relative paths working from any cwd (cf. create_server_context).
    if (SSL_CTX_load_verify_locations(ctx, qb::detail::utf8_name(qb::io::sys::resolve_resource(ca_file_path)).c_str(), nullptr) != 1) {
        // Consider logging ERR_get_error() here
        return false;
    }
    return true;
}

bool
load_ca_directory(SSL_CTX *ctx, const std::filesystem::path &ca_dir_path) {
    if (!ctx || ca_dir_path.empty())
        return false;
    if (detail::load_trusted_directory(ctx, qb::io::sys::resolve_resource(ca_dir_path)) != 1) {
        // Consider logging ERR_get_error() here
        return false;
    }
    return true;
}

bool
set_cipher_list(SSL_CTX *ctx, const std::string &ciphers) {
    if (!ctx || ciphers.empty())
        return false;
    if (SSL_CTX_set_cipher_list(ctx, ciphers.c_str()) != 1) {
        // Consider logging ERR_get_error() here
        return false;
    }
    return true;
}

bool
set_ciphersuites_tls13(SSL_CTX *ctx, const std::string &ciphersuites) {
    if (!ctx || ciphersuites.empty())
        return false;
    if (SSL_CTX_set_ciphersuites(ctx, ciphersuites.c_str()) != 1) {
        // Consider logging ERR_get_error() here
        return false;
    }
    return true;
}

bool
set_tls_protocol_versions(SSL_CTX *ctx, int min_version, int max_version) {
    if (!ctx)
        return false;
    bool success = true;
    if (min_version != 0) {
        if (SSL_CTX_set_min_proto_version(ctx, min_version) != 1) {
            // Consider logging ERR_get_error() here
            success = false;
        }
    }
    if (max_version != 0) {
        if (SSL_CTX_set_max_proto_version(ctx, max_version) != 1) {
            // Consider logging ERR_get_error() here
            success = false;
        }
    }
    return success;
}

bool
configure_mtls_server_context(SSL_CTX *ctx, const std::filesystem::path &client_ca_file_path, int verification_mode) {
    if (!ctx)
        return false;

    detail::set_verify_mode(ctx, verification_mode); // a Context's on_verify hook is kept (Huly QB-1414)

    if (!client_ca_file_path.empty()) {
        if (SSL_CTX_load_verify_locations(ctx, qb::detail::utf8_name(qb::io::sys::resolve_resource(client_ca_file_path)).c_str(), nullptr)
            != 1) {
            // Consider logging ERR_get_error() here
            return false;
        }
    }
    // If client_ca_file_path is empty, it relies on previously loaded CAs or system defaults if applicable.
    // For mTLS, it's common to have a specific CA for client certs.
    return true;
}

bool
configure_client_certificate(SSL_CTX *ctx, const std::filesystem::path &client_cert_path, const std::filesystem::path &client_key_path) {
    if (!ctx || client_cert_path.empty() || client_key_path.empty())
        return false;

    // The whole PEM chain, leaf first, as Context::identity loads it (Huly QB-611).
    if (SSL_CTX_use_certificate_chain_file(ctx, qb::detail::utf8_name(qb::io::sys::resolve_resource(client_cert_path)).c_str()) != 1) {
        // Consider logging ERR_get_error() here
        return false;
    }
    if (SSL_CTX_use_PrivateKey_file(ctx, qb::detail::utf8_name(qb::io::sys::resolve_resource(client_key_path)).c_str(), SSL_FILETYPE_PEM)
        <= 0) {
        // Consider logging ERR_get_error() here
        return false;
    }
    if (SSL_CTX_check_private_key(ctx) <= 0) {
        // Consider logging ERR_get_error() here
        return false;
    }
    return true;
}

// Helper to convert std::vector<std::string> to the format OpenSSL needs for ALPN protos
// (length-prefixed strings concatenated: <len1><proto1><len2><proto2>...)
static std::vector<unsigned char>
serialize_alpn_protocols(const std::vector<std::string> &protocols) {
    std::vector<unsigned char> out;
    for (const auto &proto : protocols) {
        if (proto.length() > 255)
            continue; // Protocol too long, skip
        out.push_back(static_cast<unsigned char>(proto.length()));
        out.insert(out.end(), proto.begin(), proto.end());
    }
    return out;
}

bool
set_alpn_protos_client(SSL_CTX *ctx, const std::vector<std::string> &protocols) {
    if (!ctx || protocols.empty())
        return false;
    std::vector<unsigned char> serialized_protos = serialize_alpn_protocols(protocols);
    if (serialized_protos.empty())
        return false; // No valid protocols to set

    if (SSL_CTX_set_alpn_protos(ctx, serialized_protos.data(), static_cast<unsigned int>(serialized_protos.size())) != 0) {
        // SSL_CTX_set_alpn_protos returns 0 on success, non-0 on failure.
        // The caller gets the failure through the return value.
        return false;
    }
    return true;
}

bool
set_alpn_selection_callback_server(SSL_CTX *ctx, SSL_CTX_alpn_select_cb_func callback, void *arg) {
    if (!ctx || !callback)
        return false;
    SSL_CTX_set_alpn_select_cb(ctx, callback, arg);
    return true; // SSL_CTX_set_alpn_select_cb doesn't have a direct error return like others, assumes success if non-null callback.
}

bool
enable_server_session_caching(SSL_CTX *ctx, long cache_size) {
    if (!ctx)
        return false;
    SSL_CTX_set_session_cache_mode(ctx, SSL_SESS_CACHE_SERVER);
    if (cache_size != 0) { // 0 means unlimited for SSL_CTX_sess_set_cache_size, OpenSSL default is SSL_SESSION_CACHE_MAX_SIZE_DEFAULT
        SSL_CTX_sess_set_cache_size(ctx, cache_size);
    }
    // Keep the session timeout already set on this context.
    return true; // These functions typically return the previous value, not direct success/failure. Assuming success.
}

bool
disable_client_session_cache(SSL_CTX *ctx) {
    if (!ctx)
        return false;
    SSL_CTX_set_session_cache_mode(ctx, SSL_SESS_CACHE_OFF | SSL_SESS_CACHE_NO_INTERNAL_STORE);
    return true;
}

bool
set_custom_verify_callback(SSL_CTX *ctx, int (*callback)(int, X509_STORE_CTX *), int verification_mode) {
    if (!ctx)
        return false;
    SSL_CTX_set_verify(ctx, verification_mode, callback);
    return true;
}

bool
set_ocsp_stapling_client_callback(SSL_CTX *ctx, int (*callback)(SSL *s, void *arg), void *arg) {
    if (!ctx)
        return false;
    SSL_CTX_set_tlsext_status_cb(ctx, callback);
    SSL_CTX_set_tlsext_status_arg(ctx, arg);
    return true;
}

bool
set_ocsp_stapling_responder_server(SSL_CTX *ctx, int (*callback)(SSL *s, void *arg), void *arg) {
    if (!ctx)
        return false;
    // For the server to provide an OCSP response, it also uses SSL_CTX_set_tlsext_status_cb.
    // The callback is responsible for calling SSL_set_tlsext_status_ocsp_resp.
    SSL_CTX_set_tlsext_status_cb(ctx, callback);
    SSL_CTX_set_tlsext_status_arg(ctx, arg);
    return true;
}

bool
set_sni_hostname_selection_callback_server(SSL_CTX *ctx, int (*callback)(SSL *s, int *al, void *arg), void *arg) {
    if (!ctx || !callback)
        return false;
    SSL_CTX_set_tlsext_servername_callback(ctx, callback);
    SSL_CTX_set_tlsext_servername_arg(ctx, arg);
    return true;
}

bool
set_keylog_callback(SSL_CTX *ctx, SSL_CTX_keylog_cb_func callback) {
    if (!ctx || !callback)
        return false;
    SSL_CTX_set_keylog_callback(ctx, callback);
    return true;
}

bool
configure_dh_parameters_server(SSL_CTX *ctx, const std::filesystem::path &dh_param_file_path) {
    if (!ctx || dh_param_file_path.empty())
        return false;
    const std::string native = qb::detail::utf8_name(qb::io::sys::resolve_resource(dh_param_file_path));

#if OPENSSL_VERSION_NUMBER >= 0x30000000L // OpenSSL 3.0+
    // Use modern EVP_PKEY approach for OpenSSL 3.0+
    const qb::detail::openssl_ptr<BIO> bio{BIO_new_file(native.c_str(), "r")};
    if (!bio) {
        // Consider logging ERR_get_error()
        return false;
    }

    qb::detail::openssl_ptr<EVP_PKEY> pkey{PEM_read_bio_Parameters(bio.get(), nullptr)};
    if (!pkey || SSL_CTX_set0_tmp_dh_pkey(ctx, pkey.get()) != 1) {
        // Consider logging ERR_get_error()
        return false;
    }
    static_cast<void>(pkey.release()); // the context's from here

#else
    // Legacy approach for older OpenSSL versions
    BIO *bio = BIO_new_file(native.c_str(), "r");
    if (!bio) {
        // Consider logging ERR_get_error()
        return false;
    }

    DH *dh = PEM_read_bio_DHparams(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);

    if (!dh) {
        // Consider logging ERR_get_error()
        return false;
    }

    if (SSL_CTX_set_tmp_dh(ctx, dh) != 1) {
        DH_free(dh);
        // Consider logging ERR_get_error()
        return false;
    }
    // For older OpenSSL versions, we need to explicitly free DH after SSL_CTX_set_tmp_dh
    DH_free(dh);
#endif

    return true;
}

bool
configure_ecdh_curves_server(SSL_CTX *ctx, const std::string &curve_names_list) {
    if (!ctx)
        return false;
#if OPENSSL_VERSION_NUMBER >= 0x10100000L
    if (!curve_names_list.empty()) {
        if (SSL_CTX_set1_curves_list(ctx, curve_names_list.c_str()) != 1) {
            return false;
        }
    }
#else
    if (!curve_names_list.empty()) {
        return false;
    }
#endif
    return true;
}

void
free_session(Session &session) {
    if (session._session_handle) {
        SSL_SESSION_free(session._session_handle);
        session._session_handle = nullptr;
    }
}

bool
enable_post_handshake_auth_server(SSL_CTX *ctx) {
    if (!ctx)
        return false;
#if OPENSSL_VERSION_NUMBER >= 0x10101000L // SSL_CTX_set_post_handshake_auth available from 1.1.1
    SSL_CTX_set_post_handshake_auth(ctx, 1);
    return true;
#else
    return false; // Feature not available
#endif
}

} // namespace qb::io::ssl

namespace qb::io::tcp::ssl {

namespace {

// The error of a write on a socket whose sending side is shut down, for a write OpenSSL refuses for the same reason; and
// the error of a connection aborted on this side, for a socket error OpenSSL ended the session on.
#if defined(_WIN32)
constexpr int tls_write_after_shutdown = WSAESHUTDOWN;
constexpr int tls_session_aborted      = WSAECONNABORTED;
#else
constexpr int tls_write_after_shutdown = EPIPE;
constexpr int tls_session_aborted      = ECONNABORTED;
#endif

// Whether OpenSSL ended the session: its error state, which SSL_state_string() names "SSLERR" (OpenSSL 4 enters it on
// a socket error a receive or a write of application data met; OpenSSL 3 never does on one -- Huly QB-1270). Out of line:
// failure paths alone, and kept out of handCheck(), whose connected path every read and write takes.
QB_NOINLINE QB_COLD bool
ended_by_openssl(SSL *ssl) noexcept {
    const char *state = SSL_state_string(ssl);
    return state && std::string_view(state) == "SSLERR";
}

// The SSL library's reason for the call that failed: the FIRST error of the queue that is the SSL library's, 0 when
// it raised none (Huly QB-1284). Another library's entries can come before it -- a store's lookups on a host with no
// default certificate store, a provider's "bad decrypt", a system error -- and OpenSSL 3.2 and later raise a wrapper
// after it, SSL_R_RECORD_LAYER_FAILURE, for every record-layer fault: the queue's first names the lower library, its
// last the wrapper, one code for an undecryptable record, an over-long one and another version's (measured on 3.5.10
// and 4.1.1; 3.0 raises no wrapper). OpenSSL peeks at its first and last entries only: the queue is read whole and
// raised again as it was -- each entry's library, reason, file, line, function and text, the text whole --, so that
// get_last_ssl_error_string() and an application reading it after the call find it unchanged. No copy: an entry's file,
// function and text are OpenSSL's own strings, held in the slot of its ring until the slot is taken again; OpenSSL keeps
// one slot of its 16 free (15 entries), so the entries, raised again in their order, each take the slot of the entry
// before it -- already raised --, and every string is read before its slot is reused (measured full and wrapped, under
// the sanitizers). What cannot be put back: a mark (none is there: the queue is emptied before each of the socket's
// OpenSSL calls, a caller's marks with it), and a datum that is no string (none of OpenSSL's own entries carries one),
// put back without it. OpenSSL keeps 15 entries and drops the oldest past that (3.0 to 4.1): a call that raised more
// leaves a queue whose first is not the call's first, and the rule tells the first SSL-library entry of what is left.
unsigned long
ssl_library_reason() noexcept {
    struct entry {
        unsigned long code;
        const char   *file;
        int           line;
        const char   *func;
        const char   *text; ///< nullptr: no string datum
    };
    entry         queue[32]; // OpenSSL's ring holds 15; room past it, so that a larger one loses nothing here
    int           kept   = 0;
    unsigned long reason = 0;
    for (;;) {
        const char   *file = nullptr, *func = nullptr, *data = nullptr;
        int           line = 0, flags = 0;
        unsigned long code = ERR_get_error_all(&file, &line, &func, &data, &flags);
        if (code == 0)
            break;
        if (reason == 0 && !ERR_SYSTEM_ERROR(code) && ERR_GET_LIB(code) == ERR_LIB_SSL)
            reason = code;
        if (kept < 32) {
            entry &e = queue[kept++];
            e.code   = code;
            e.file   = file;
            e.line   = line;
            e.func   = func;
            e.text   = data != nullptr && (flags & ERR_TXT_STRING) != 0 && *data != '\0' ? data : nullptr;
        }
    }
    for (int i = 0; i < kept; ++i) {
        entry const &e = queue[i];
        ERR_new();
        ERR_set_debug(e.file, e.line, e.func);
        const int lib = ERR_SYSTEM_ERROR(e.code) ? ERR_LIB_SYS : ERR_GET_LIB(e.code);
        ERR_set_error(lib, ERR_GET_REASON(e.code), nullptr);
        if (e.text != nullptr)
            ERR_add_error_data(1, e.text); // appended whole: ERR_set_error()'s format would cut at ERR_MAX_DATA_SIZE
    }
    return reason;
}

/// Why OpenSSL refused a step of a client's set-up: ssl_library_reason()'s rule -- the first entry the SSL library
/// raised, else the first -- over what the step queued alone, above the mark of @p step, the scope it runs under (the
/// whole queue where the scope found it empty, and set none); 0 when it queued nothing (Huly QB-1395). The scope removes
/// these entries at its end, so they may be taken off here: from the newest down to the mark, the one way OpenSSL gives
/// to reach the first, since 3.3 (ERR_pop()). OpenSSL 3.0 to 3.2 are read in their thread state, which their header
/// shows; built without what 3.0 deprecated, they show none, and the newest entry is told.
QB_NOINLINE QB_COLD unsigned long
refusal_reason([[maybe_unused]] qb::detail::openssl_error_scope const &step) noexcept {
    unsigned long first = 0, first_ssl = 0;
    const auto    older = [&first, &first_ssl](unsigned long const code) noexcept { // the last one given is the first queued
        if (code == 0)
            return;
        first = code;
        if (!ERR_SYSTEM_ERROR(code) && ERR_GET_LIB(code) == ERR_LIB_SSL)
            first_ssl = code;
    };
#if OPENSSL_VERSION_NUMBER >= 0x30300000L
    for (;;) {
        const unsigned long newest = ERR_peek_last_error(); // before the count: it drops what OpenSSL left to be cleared later
        if (ERR_count_to_mark() == 0)
            break;
        older(newest);
        ERR_pop();
    }
#elif !defined(OPENSSL_NO_DEPRECATED_3_0)
    DISABLE_WARNING_PUSH
    DISABLE_WARNING_DEPRECATED
    if (const ERR_STATE *const queue = ERR_get_state())
        for (int at = queue->top; at != queue->bottom && queue->err_marks[at] == 0; at = at > 0 ? at - 1 : ERR_NUM_ERRORS - 1)
            if ((queue->err_flags[at] & ERR_FLAG_CLEAR) == 0)
                older(queue->err_buffer[at]);
    DISABLE_WARNING_POP
#else
    older(step.code());
#endif
    return first_ssl != 0 ? first_ssl : first;
}

bool
apply_sni_hostname(SSL *ssl_handle, const std::string &hostname) noexcept {
    return hostname.empty() || SSL_set_tlsext_host_name(ssl_handle, hostname.c_str()) == 1;
}

/// A setting there is no memory for, refused as OpenSSL refuses one: false, the reason in the thread's queue.
QB_NOINLINE QB_COLD bool
no_memory_for_a_setting() noexcept {
    ERR_raise(ERR_LIB_SSL, ERR_R_MALLOC_FAILURE);
    return false;
}

/// Keeps a copy of @p setting in @p into, unchanged when there is no memory for it.
template <typename Setting>
bool
keep_setting(Setting &into, Setting const &setting) noexcept {
    try {
        if constexpr (std::is_same_v<Setting, std::string>)
            into = setting; // all of it or nothing, in the room it has
        else
            Setting(setting).swap(into);
        return true;
    } catch (...) {
        return no_memory_for_a_setting();
    }
}

bool
apply_alpn_protocols(SSL *ssl_handle, const std::vector<std::string> &protocols) noexcept try {
    if (protocols.empty())
        return true;

    std::vector<unsigned char> serialized = qb::io::ssl::serialize_alpn_protocols(protocols);
    if (serialized.empty())
        return false;

    return SSL_set_alpn_protos(ssl_handle, serialized.data(), static_cast<unsigned int>(serialized.size())) == 0;
} catch (...) {
    return no_memory_for_a_setting();
}

// Install the per-connection hostname/IP verification target on `ssl` (no-op for an empty hostname,
// e.g. a Unix-domain transport, where only the chain is checked). Fails CLOSED: if the target cannot
// be installed, a reject-every-certificate callback aborts the handshake — silently continuing would
// leave only chain verification and accept a valid-chain cert issued for a DIFFERENT host (a MITM hole).
void
apply_hostname_target(SSL *ssl, const std::string &hostname) noexcept {
    if (hostname.empty())
        return;
    X509_VERIFY_PARAM *param = SSL_get0_param(ssl);
    if (!param)
        return;
    X509_VERIFY_PARAM_set_hostflags(param, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
    unsigned char ip_buf[sizeof(struct in6_addr)];
    int           rc;
    if (inet_pton(AF_INET, hostname.c_str(), ip_buf) == 1 || inet_pton(AF_INET6, hostname.c_str(), ip_buf) == 1) {
        // Literal IP target: match against the certificate's IP SANs.
        rc = X509_VERIFY_PARAM_set1_ip_asc(param, hostname.c_str());
    } else {
        // DNS name target: match against the certificate's CN / DNS SANs.
        rc = X509_VERIFY_PARAM_set1_host(param, hostname.c_str(), 0);
    }
    if (rc != 1) {
        SSL_set_verify(ssl, SSL_VERIFY_PEER, [](int, X509_STORE_CTX *) -> int { return 0; });
    }
}

// Secure-by-default peer verification for the AUTO-created client context, where THIS socket owns the
// policy. When `insecure` is false (the default), the handshake must validate the server certificate
// chain (SSL_VERIFY_PEER, against the trust store on the SSL_CTX) and the certificate must match the
// target hostname/IP. When `insecure` is true (set_insecure()), verification is turned off.
void
apply_client_peer_verification(SSL *ssl, const std::string &hostname, bool insecure) noexcept {
    if (!ssl)
        return;
    if (insecure) {
        SSL_set_verify(ssl, SSL_VERIFY_NONE, nullptr);
        return;
    }
    // On a client, SSL_VERIFY_PEER makes OpenSSL abort the handshake when the
    // certificate chain cannot be verified against the trust store.
    SSL_set_verify(ssl, SSL_VERIFY_PEER, nullptr);
    apply_hostname_target(ssl, hostname);
}

} // namespace

socket::socket() noexcept
    : tcp::socket()
    , _ssl_handle(nullptr, SSL_free)
    , _connected(false) {}

socket::socket(SSL *ctx, tcp::socket &sock) noexcept
    : tcp::socket(std::move(sock))
    , _ssl_handle(ctx, SSL_free)
    , _connected(false)
    , _read_wants_write(write_first::first_step) {}

socket::socket(qb::io::ssl::Context ctx) noexcept
    : tcp::socket()
    , _ssl_handle(nullptr, SSL_free)
    , _connected(false)
    , _ctx(std::move(ctx)) {}

void
socket::release_ssl_() noexcept {
    if (_ssl_handle) {
        // SSL_free (via the unique_ptr deleter) drops THIS SSL's reference to its
        // reference-counted SSL_CTX. We never SSL_CTX_free directly: the context is destroyed
        // automatically when its last referencing SSL is freed. For the auto-connect() path
        // this socket already dropped its creator reference right after SSL_new (see connect()),
        // so SSL_free here releases the final reference; for a caller-provided or listener-shared
        // context, the other holders' references keep it alive (the old SSL_is_server heuristic
        // wrongly freed any client-mode context and tore shared ones out from under their users).
        // Its session first: an SSL object freed while its connection was never ended here -- a socket destroyed or
        // assigned while connected -- would have its session discarded (end_session_). No I/O.
        static_cast<void>(end_session_(session_end::quiet));
        _ssl_handle.reset(nullptr); // SSL_free
        _connected        = false;
        _read_wants_write = write_first::no;
        _write_wants_read = false;
        _handshake_retry  = false;
    }
}

socket::~socket() noexcept {
    release_ssl_();
}

socket &
socket::operator=(socket &&rhs) noexcept {
    if (this == &rhs)
        return *this;
    // Release our current SSL before taking over rhs: SSL_free (via the unique_ptr deleter)
    // drops this SSL's reference to its reference-counted SSL_CTX, so the context is freed only
    // once its last referencing SSL is gone — nothing leaks and a shared context is never
    // over-freed.
    release_ssl_();
    tcp::socket::operator=(std::move(rhs));
    _ssl_handle                 = std::move(rhs._ssl_handle);
    _connected                  = std::exchange(rhs._connected, false); // the moved-from socket has no session
    _stream_cut                 = rhs._stream_cut;
    _read_wants_write           = rhs._read_wants_write;
    _write_wants_read           = rhs._write_wants_read;
    _handshake_retry            = rhs._handshake_retry;
    _failure_kind               = std::exchange(rhs._failure_kind, failure_none); // one owner: the moved-from socket answers none
    _failure_value              = std::exchange(rhs._failure_value, 0);
    _failure_detail             = std::exchange(rhs._failure_detail, std::int16_t{0});
    _pending_sni_hostname       = std::move(rhs._pending_sni_hostname);
    _pending_alpn_protocols     = std::move(rhs._pending_alpn_protocols);
    _pending_session            = std::move(rhs._pending_session);
    _pending_disable_resumption = rhs._pending_disable_resumption;
    _pending_request_ocsp       = rhs._pending_request_ocsp;
    _verify_peer                = rhs._verify_peer;
    _ctx                        = std::move(rhs._ctx);
    return *this;
}

void
socket::init(SSL *handle) noexcept {
    _connected = false;
    // reset() SSL_free's any previous handle, which drops that SSL's reference to its
    // reference-counted SSL_CTX; the incoming handle carries its own reference. No manual
    // SSL_CTX_free — the context lives as long as some SSL references it, so a caller-provided
    // or shared context is never torn out from under its other users.
    static_cast<void>(end_session_(session_end::quiet)); // the previous handle's session, as release_ssl_() ends it
    _ssl_handle.reset(handle);
    _stream_cut       = false; // another SSL object, another stream
    _read_wants_write = write_first::first_step;
    _write_wants_read = false;
    _handshake_retry  = false;
    _failure_kind     = failure_none; // another SSL object, another connection's failure
    if (_ssl_handle)
        apply_pending_client_settings();
}

bool
socket::apply_pending_client_settings() noexcept {
    if (!_ssl_handle)
        return true;

    auto *ssl = ssl_handle();
    if (!apply_sni_hostname(ssl, _pending_sni_hostname) || !apply_alpn_protocols(ssl, _pending_alpn_protocols))
        return false;
    if (_pending_disable_resumption) {
        // Deferred disable_session_resumption(): mutually exclusive with a pending session (each setter
        // clears the other), so this never fights the _pending_session block below.
        SSL_set_options(ssl, SSL_OP_NO_TICKET | SSL_OP_NO_SESSION_RESUMPTION_ON_RENEGOTIATION);
        SSL_set_session(ssl, nullptr);
        _pending_disable_resumption = false;
    }
    if (_pending_session) {
        SSL_set_session(ssl, _pending_session.get()); // SSL takes its own reference; drop our deferred one
        _pending_session.reset();
    }
    if (_pending_request_ocsp) {
        SSL_set_tlsext_status_type(ssl, TLSEXT_STATUSTYPE_ocsp); // deferred request_ocsp_stapling(true)
        _pending_request_ocsp = false;
    }
    return true;
}

bool
socket::ensure_client_ssl_() noexcept {
    if (_ssl_handle)
        return true;
    if (_ctx.native() != nullptr) {
        // A Context (carrying an SSL_CTX) was supplied. FAIL CLOSED if it is not ok() — a config step
        // failed (trust()/identity()/ciphers()/...): do NOT silently fall back to a generic auto-created
        // context, which would trust a different anchor and drop the client identity (a security
        // downgrade). Keying off native() (was a Context supplied?) not ok() is what makes this closed.
        if (!_ctx.ok())
            return false;
        // Built from an ssl::Context: mint the per-connection SSL from the shared context.
        _ssl_handle.reset(SSL_new(_ctx.native()));
        return _ssl_handle != nullptr;
    }
    // No context supplied -> auto-create a secure-by-default client context (TLS 1.2+, system trust store).
    const auto ctx = SSL_CTX_new(TLS_client_method());
    if (ctx) {
        SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
        if (_verify_peer)
            qb::io::ssl::detail::load_default_trust(ctx);
    }
    _ssl_handle.reset(SSL_new(ctx));
    // SSL_new() took its own reference to the reference-counted SSL_CTX; drop our creator reference now
    // so the context is destroyed exactly when this socket's SSL is freed (teardown never SSL_CTX_free's
    // directly). On SSL_new failure this drops the sole reference and frees the context; no-op if null.
    SSL_CTX_free(ctx);
    return _ssl_handle != nullptr;
}

void
socket::apply_client_verification_(const std::string &hostname) noexcept {
    auto *ssl = ssl_handle();
    if (!ssl)
        return;
    if (_ctx.native() == nullptr) {
        // Auto-created context (no Context supplied): this socket owns the verification policy.
        apply_client_peer_verification(ssl, hostname, !_verify_peer);
        return;
    }
    // Context path (native non-null AND ok() — ensure_client_ssl_ already failed closed otherwise): the
    // ssl::Context owns the verify mode. An explicit set_insecure() still wins.
    if (!_verify_peer) {
        SSL_set_verify(ssl, SSL_VERIFY_NONE, nullptr);
        return;
    }
    // Respect the context's mode; add the per-connection hostname target only when it verifies the peer.
    if ((SSL_get_verify_mode(ssl) & SSL_VERIFY_PEER) != 0)
        apply_hostname_target(ssl, hostname);
}

namespace {
// The error of the call a handshake step met and kept for a step made again (`handCheck()`: ENOBUFS, an EINTR), which
// the io layer is told as a would-block: a blocking connect, for which no step is made again, tells this one.
// Written by `handCheck()` right before it answers, read by its caller right after.
thread_local int handshake_kept_error = 0;

/// Empties the thread's OpenSSL error queue, before a call SSL_get_error() judges by it. An empty one is left alone:
/// emptying visits each of its slots. ERR_set_mark() answers 0 on an empty queue, and marks another, which goes with its
/// entries. ERR_peek_error() would not say it: a slot taken and given no code answers 0, and hides what is behind it.
void
empty_error_queue() noexcept {
    if (ERR_set_mark() != 0) [[unlikely]]
        ERR_clear_error();
}

/// ssl::attach_socket() for a call that tells a refusal by the thread's error (not_attached_()): what OpenSSL queued for
/// it goes, the program's entries stay (Huly QB-1395). A session already attached both ways -- at every step after its
/// first -- has nothing made for it, and pays no scope.
bool
attached(SSL *const ssl, ::socket_type const descriptor) noexcept {
    return qb::io::ssl::attach_unless_attached(ssl, descriptor, [](SSL *const session, int const fd) {
        const qb::detail::openssl_error_scope queued;
        return SSL_set_fd(session, fd);
    });
}

/// Whether a handshake step refused with ENOTCONN or EPIPE, nothing exchanged before it, met a TCP connect still under
/// way, which Linux answers with a would-block and Windows with ENOTCONN (so does macOS, where OpenSSL takes it for a
/// would-block by itself): the system gave the socket its local address, and holds no error for it. The connect's end is
/// a writability. Of a connect that failed, the thread is left the connect's own error: macOS answers EPIPE to every send
/// made after it, and keeps that error for SO_ERROR. Reading it there empties it, as the send itself does on Linux
/// (Windows keeps it): whoever asks this socket for SO_ERROR after the step reads 0, and the step alone tells the error.
/// The connector asks before its first TLS step, and over STARTTLS at each event: a step that told this one is its last.
bool
connect_under_way(SSL *const ssl, ::socket_type const fd) noexcept {
    const int refused = qb::io::socket::get_last_errno();
    if (BIO_number_written(SSL_get_wbio(ssl)) != 0 || BIO_number_read(SSL_get_rbio(ssl)) != 0)
        return false; // a connection that was up: the error of its own call
    int failed = 0;
    if (qb::io::socket::get_optval(fd, SOL_SOCKET, SO_ERROR, failed) == 0 && failed != 0) {
        qb::io::socket::set_last_errno(failed);
        return false;
    }
    const bool under_way = refused == ENOTCONN && qb::io::socket::local_endpoint(fd).port() != 0;
    qb::io::socket::set_last_errno(refused);
    return under_way;
}
} // namespace

int
socket::handCheck() noexcept {
    if (_connected)
        return 1;
    if (!set_up_())
        return fail_with_(ENOTCONN);
    SSL *const ssl = _ssl_handle.get();
    // A read() or a write() that begins the handshake of a connection n_connect() opened: OpenSSL holds no descriptor yet.
    if (_read_wants_write == write_first::first_step && !SSL_get_wbio(ssl) && !attached(ssl, native_handle()))
        return not_attached_();
    // OpenSSL requires an EMPTY thread error queue before an SSL I/O call for SSL_get_error() to be reliable: a stale
    // entry left by an unrelated op on this VirtualCore thread (many TLS sessions share one thread) can turn a benign
    // WANT_READ/WANT_WRITE into SSL_ERROR_SSL and tear down a healthy handshake. Clear it first -- and the system error,
    // as write() does: what the SYSCALL arm reads is the call's own, or none (a step made again, Huly QB-1284).
    empty_error_queue();
    qb::io::socket::set_last_errno(0);
    _handshake_retry  = false;
    _read_wants_write = write_first::no;
    auto ret          = SSL_do_handshake(ssl);
    if (ret != 1) {
        auto err = SSL_get_error(ssl, ret);
        switch (err) {
            case SSL_ERROR_WANT_WRITE:
                _read_wants_write = write_first::refused; // whoever made this step: an object started now waits for room
                return 0;
            case SSL_ERROR_WANT_READ:
                return 0;
            case SSL_ERROR_SYSCALL:
                // A socket error the io layer tries again after (ENOBUFS, an EINTR from a BIO that fails a call with it),
                // where OpenSSL keeps the handshake: the step is made again when the socket can take a write -- this
                // side's flight is what such an error meets, and on a writable socket the step is made at once
                // (handshake_wants_write(); a read's, as read() says). Taken for a reset, it ended a connection OpenSSL
                // let go on (Huly QB-1270). Where OpenSSL ended it, as below. And the first step on a connect still under way.
                if ((qb::io::socket::not_send_error(qb::io::socket::get_last_errno())
                     || ((qb::io::socket::get_last_errno() == ENOTCONN || qb::io::socket::get_last_errno() == EPIPE)
                         && connect_under_way(ssl, native_handle())))
                    && !ended_by_openssl(ssl)) {
                    _handshake_retry     = true;
                    _read_wants_write    = write_first::refused;
                    handshake_kept_error = qb::io::socket::get_last_errno(); // the call's own, for a caller that is final
                    qb::io::socket::set_last_errno(EWOULDBLOCK);
                    return 0;
                }
                [[fallthrough]];
            default:
                // A handshake that did not complete tells why, with the error of the call that failed: OpenSSL's, a
                // socket error, the peer's end before it completed, an answer qb does not resume -- never the close's
                // own error (`shutdown()`), never a clean end, whoever ended it.
                return handshake_failed_(err);
        }
    }
    _connected = true;
    return 1;
}

// The TCP connect falls back through the addresses as tcp::socket's does (Huly QB-164); the TLS layer is set
// up once, on the address that answered. A TLS failure is not a reason to try the next address -- the same
// certificate and the same server would answer -- so the fallback is TCP only, and only on a descriptor
// this socket opens itself.

int
socket::connect(std::vector<qb::io::endpoint> const &endpoints, std::string const &hostname) noexcept {
    begin_connect_(); // a record speaks of the connect that carries it
    if (endpoints.empty())
        return fail_with_(EADDRNOTAVAIL); // no address to try
    const bool own_fd = !is_open();
    auto       ret    = -1;
    auto       err    = 0;
    for (std::size_t i = 0; i < endpoints.size(); ++i) {
        if (i > 0) {
            if (!own_fd)
                break;
            close(); // a failed connect leaves the descriptor unusable: the next attempt opens its own
        }
        ret = tcp::socket::connect(endpoints[i]);
        err = qb::io::socket::get_last_errno();
        if (ret == 0 || err == EISCONN)
            break;
    }
    return finish_client_connect_(ret, err, hostname);
}

int
socket::connect(std::vector<qb::io::endpoint> const &endpoints, std::string const &hostname, qb::duration wtimeout) noexcept {
    begin_connect_(); // a record speaks of the connect that carries it
    if (endpoints.empty())
        return fail_with_(EADDRNOTAVAIL); // no address to try
    const bool own_fd   = !is_open();
    auto const deadline = qb::mono_now() + wtimeout;
    auto       ret      = -1;
    auto       err      = 0;
    for (std::size_t i = 0; i < endpoints.size(); ++i) {
        if (i > 0) {
            if (!own_fd || qb::mono_now() >= deadline)
                break;
            close();
        }
        ret = tcp::socket::connect(endpoints[i], tcp::connect_attempt_budget(deadline - qb::mono_now(), endpoints.size() - i));
        err = qb::io::socket::get_last_errno();
        if (ret == 0 || err == EISCONN)
            break;
    }
    return finish_client_connect_(ret, err, hostname);
}

int
socket::connect_in(int af, std::string const &host, uint16_t port) noexcept {
    begin_connect_(); // a record speaks of the connect that carries it
    try {
        return connect(tcp::resolve_endpoints(af, host, port), host);
    } catch (...) {
        return fail_with_(qb::io::socket_error_no_memory); // the endpoints' list could not be built: an allocation
    }
}

int
socket::connect_in(int af, std::string const &host, uint16_t port, qb::duration wtimeout) noexcept {
    begin_connect_(); // a record speaks of the connect that carries it
    try {
        return connect(tcp::resolve_endpoints(af, host, port), host, wtimeout);
    } catch (...) {
        return fail_with_(qb::io::socket_error_no_memory); // the endpoints' list could not be built: an allocation
    }
}

// Shared completion for the two blocking connect() overloads, which differ ONLY in whether the TCP
// connect is time-bounded. Everything after that is identical — the connect-error gate, the client-SSL
// setup (setup_client_ssl: mint/SNI/ALPN/session/verify/connect_state, itself shared with
// n_connect()/init_client()), the fd attach, and the inline handshake — so it lives here once.
int
socket::finish_client_connect_(int ret, int err, const std::string &hostname) noexcept {
    if (ret != 0 && !connect_in_progress(err) && err != EISCONN)
        return ret;
    if (setup_client_ssl(hostname) != 0) // mints the SSL + applies SNI/ALPN/session/verify; records a refusal
        return SocketStatus::Error;      // the marker, the record, the socket shut down as a failed handshake leaves it
    if (!attached(ssl_handle(), native_handle()))
        return not_attached_(); // LCOV_EXCL_LINE GCOVR_EXCL_LINE
    if (ret != 0 && connect_in_progress(err)) {
        // The connect is under way: its own error, set again -- the setup above can leave another in the thread's (a
        // host with no default certificate file: ENOENT from SSL_CTX_set_default_verify_paths(); on Windows 203, ERROR_ENVVAR_NOT_FOUND,
        // for every client that verifies), and the caller reads this -1 by that error, as n_connect() says (Huly QB-1284).
        qb::io::socket::set_last_errno(err);
        return ret;
    }
    const int handshake = handCheck();
    if (handshake == 0 && _handshake_retry) {
        // A socket error handCheck() kept for a step made again (Huly QB-1270): a blocking connect makes none, its -1 is
        // final, and it tells the error of the call that failed -- never the would-block handCheck() answers the io
        // layer, which says the opposite --, set again over the close: a shutdown() FAILS on POSIX
        // once the peer has reset the connection (ENOTCONN), and one that succeeds clears the last error on Windows.
        const int kept = handshake_kept_error;
        disconnect();
        qb::io::socket::set_last_errno(kept);
        return -1;
    }
    return handshake < 0 ? -1 : 0;
}

int
socket::connect(endpoint const &ep, std::string const &hostname) noexcept {
    begin_connect_(); // a record speaks of the connect that carries it
    const auto ret = tcp::socket::connect(ep);
    const int  err = qb::io::socket::get_last_errno();
    return finish_client_connect_(ret, err, hostname);
}

int
socket::connect(endpoint const &ep, std::string const &hostname, qb::duration wtimeout) noexcept {
    begin_connect_(); // a record speaks of the connect that carries it
    const auto ret = tcp::socket::connect(ep, wtimeout);
    const int  err = qb::io::socket::get_last_errno();
    return finish_client_connect_(ret, err, hostname);
}

int
socket::connect(uri const &u) noexcept try {
    begin_connect_(); // a record speaks of the connect that carries it
    switch (u.af()) {
        case AF_INET:
        case AF_INET6:
            // Ensure hostname from URI is used for SNI
            return connect_in(u.af(), std::string(u.host()), u.u_port());
        case AF_UNIX:
            const auto path = std::string(u.path()) + std::string(u.host());
            return connect(endpoint().as_un(path.c_str()));
    }
    return fail_with_(EAFNOSUPPORT); // a family the URI names that this socket does not connect
} catch (...) {
    return fail_with_(qb::io::socket_error_no_memory); // the URI's name could not be copied: an allocation
}

int
socket::connect(uri const &u, qb::duration wtimeout) noexcept try {
    begin_connect_(); // a record speaks of the connect that carries it
    switch (u.af()) {
        case AF_INET:
        case AF_INET6:
            return connect_in(u.af(), std::string(u.host()), u.u_port(), wtimeout);
        case AF_UNIX:
            const auto path = std::string(u.path()) + std::string(u.host());
            return connect(endpoint().as_un(path.c_str()), "", wtimeout);
    }
    return fail_with_(EAFNOSUPPORT);
} catch (...) {
    return fail_with_(qb::io::socket_error_no_memory); // the URI's name could not be copied: an allocation
}

int
socket::connect_v4(std::string const &host, uint16_t port) noexcept {
    return connect_in(AF_INET, host, port);
}

int
socket::connect_v6(std::string const &host, uint16_t port) noexcept {
    return connect_in(AF_INET6, host, port);
}

int
socket::connect_un(std::filesystem::path const &path) noexcept {
    begin_connect_(); // a record speaks of the connect that carries it, one whose name is refused too
    endpoint at;
    return qb::detail::unix_address(path, at) ? connect(at) : -1;
}

// NON BLOCKING
// Non-blocking: an address is left for the next only when its TCP connect fails at once (see tcp::socket);
// one in progress, or connected, gets the client TLS state here and is the caller's to complete.
int
socket::n_connect_in(int af, std::string const &host, uint16_t port) noexcept {
    begin_connect_(); // a record speaks of the connect that carries it
    try {
        const bool own_fd    = !is_open();
        auto const endpoints = tcp::resolve_endpoints(af, host, port);
        auto       ret       = endpoints.empty() ? fail_with_(EADDRNOTAVAIL) : -1; // no address to try
        for (std::size_t i = 0; i < endpoints.size(); ++i) {
            if (i > 0) {
                if (!own_fd)
                    break;
                close();
            }
            ret = n_connect(endpoints[i], host);
            if (ret == 0 || connect_in_progress(qb::io::socket::get_last_errno()))
                break;
        }
        return ret;
    } catch (...) {
        return fail_with_(qb::io::socket_error_no_memory); // the endpoints' list could not be built: an allocation
    }
}

namespace {
/// Another session object for the next connection, with what `last` carries -- the settings, the program's own among them,
/// and the TLS session to resume --, null where OpenSSL refuses it; for a session whose connection ended with a
/// renegotiation unfinished. OpenSSL clears a session object at the first step of another handshake, that alone excepted:
/// SSL_clear() refuses the object, for good. SSL_dup() leaves out what a session was asked by calls of its own: the name it
/// sends and the staple it asks for are carried here, and the socket's own ALPN list by apply_pending_client_settings().
/// What OpenSSL does not give back is said at ssl_handle(); a check among it is never dropped: null then.
SSL *
without_its_renegotiation(SSL *const last) noexcept {
    // The program's data (SSL_set_app_data()) are copied only where the process has made an index for a session's data:
    // SSL_dup() fails on them otherwise.
    static std::atomic<int> an_index{-1};
    if (an_index.load(std::memory_order_relaxed) < 0)
        an_index.store(SSL_get_ex_new_index(0, nullptr, nullptr, nullptr, nullptr), std::memory_order_relaxed);
    SSL_set_connect_state(last); // at rest: SSL_dup() copies such a session, and shares any other
    SSL *const next = SSL_dup(last);
    if (!next)
        return nullptr;
    const char *const name    = SSL_get_servername(last, TLSEXT_NAMETYPE_host_name);
    bool              carried = next != last // else shared: an allocation refused above left it as it was, not at rest
                                && (!name || SSL_set_tlsext_host_name(next, name) == 1);
    if (carried)
        SSL_set_tlsext_status_type(next, SSL_get_tlsext_status_type(last));
#ifndef OPENSSL_NO_CT
    carried = carried && SSL_ct_is_enabled(next) == SSL_ct_is_enabled(last); // copied from OpenSSL 4.1 on; it cannot be read
#endif
    if (carried)
        return next;
    SSL_free(next);
    return nullptr;
}
} // namespace

int
socket::setup_client_ssl(std::string const &hostname) noexcept {
    // The set-up leaves the thread's OpenSSL error queue as it found it, served or refused: the program's entries and
    // their marks where they were, none of its own above them (Huly QB-1284). Each step runs under a scope of its own,
    // which takes off what the step queued; a refusal's reason is read there first, and told by tls_failure(): the
    // refused step's, whatever the program or a step served before it left in the queue, the same entry included (Huly
    // QB-1395). 3.3.0 kept the program's entries through the set-up too, and emptied the queue at the connection's
    // first handshake step, as this file still does; a socket that makes its own verifying context loses them here, in
    // the store OpenSSL loads, which empties the queue itself.
    using qb::detail::openssl_error_scope;
    {
        const openssl_error_scope queued;
        if (!ensure_client_ssl_())
            return setup_refused_(_ctx.native() != nullptr && !_ctx.ok() ? setup_context_not_ok : setup_session_refused,
                                  refusal_reason(queued));
        // A socket BIO is one connection's (its end of stream, its kernel TLS state). A reconnect that kept this SSL
        // object may get the descriptor just closed, which attach_socket() takes for attached (Huly QB-1004): a new
        // BIO at its attach.
        SSL_set_bio(ssl_handle(), nullptr, nullptr);
        if (SSL_renegotiate_pending(ssl_handle())) [[unlikely]] {
            SSL *const next = without_its_renegotiation(ssl_handle());
            if (!next)
                return setup_refused_(setup_session_refused, refusal_reason(queued));
            _ssl_handle.reset(next);
        }
    }
    _connected        = false;                   // another connection: no handshake of it yet -- a close() alone left it set (QB-1284)
    _read_wants_write = write_first::first_step; // which this side begins
    _stream_cut       = false;                   // another connection, another stream
    _failure_kind     = failure_none;            // and its own failure
    {
        const openssl_error_scope queued;
        if ((!hostname.empty() && !keep_setting(_pending_sni_hostname, hostname)) || !apply_pending_client_settings())
            return setup_refused_(setup_setting_refused, refusal_reason(queued));
        // Secure-by-default certificate-chain + hostname verification. For the auto-created context this
        // socket owns the policy; for a bound ssl::Context it respects the context's verify mode. A prior
        // set_insecure() disables verification either way.
        apply_client_verification_(_pending_sni_hostname);
    }
    // The state last. SSL_set_connect_state() returns nothing: an allocation refused inside it is told by the queue
    // alone, and leaves a session whose next use reads a null pointer inside libssl.
    const openssl_error_scope queued;
    SSL_set_connect_state(ssl_handle());
    return queued.code() == 0 ? 0 : setup_refused_(setup_session_refused, refusal_reason(queued));
}

int
socket::init_client(std::string const &hostname) noexcept {
    // STARTTLS / opportunistic upgrade: the fd is already connected (and may have
    // carried a plaintext negotiation). Just set up the client SSL state; the
    // handshake itself is driven later via handshake_status() from the event loop.
    return setup_client_ssl(hostname);
}

int
socket::n_connect(endpoint const &ep, std::string const &hostname) noexcept {
    begin_connect_(); // a record speaks of the connect that carries it
    const auto ret = tcp::socket::n_connect(ep);
    // Read the connect's errno BEFORE minting the SSL state, and hand it back AFTER. On Windows the
    // thread's last-error (WSAGetLastError) is the same slot every successful Win32 call may clear,
    // and OpenSSL's one-time library init runs inside the process's FIRST SSL_CTX_new() — measured:
    // that call, and only that one, turned a pending WSAEWOULDBLOCK into 0. A caller that reads
    // get_last_errno() after a -1 from here (async::tcp::connector::run() does, to tell "in
    // progress" from "failed") therefore saw 0 for the first TLS client connect of a process and
    // reported it as a failure. POSIX errno is untouched by the same calls, which is why nothing
    // else ever saw it.
    const int err = qb::io::socket::get_last_errno();
    if (ret != 0 && !connect_in_progress(err))
        return ret;
    if (setup_client_ssl(hostname) != 0)
        return SocketStatus::Error;
    if (ret != 0)
        qb::io::socket::set_last_errno(err);
    return ret;
}

// used for async
int
socket::connected() noexcept {
    if (!set_up_())
        return fail_with_(ENOTCONN); // no TLS session to complete
    const auto h_ssl = ssl_handle();
    if (!attached(h_ssl, native_handle()))
        return not_attached_();
    return handCheck() < 0 ? -1 : 0;
}

int
socket::handshake_status() noexcept {
    if (!set_up_())
        return fail_with_(ENOTCONN); // no TLS session to step
    const auto h_ssl = ssl_handle();
    if (!attached(h_ssl, native_handle()))
        return not_attached_();
    return handCheck();
}

bool
socket::handshake_wants_write() const noexcept {
    // The rwstate SSL_do_handshake left in handCheck(): SSL_get_error() derives WANT_WRITE from it on a socket BIO. And a
    // socket error handCheck() kept: made again when the socket can take a write (Huly QB-1270).
    return _ssl_handle && (_handshake_retry || SSL_want_write(_ssl_handle.get()));
}

bool
socket::handshake_complete() const noexcept {
    return _connected && is_open(); // a close() leaves the flag to the next setup: the descriptor says it (Huly QB-1284)
}

int
socket::n_connect(uri const &u) noexcept try {
    begin_connect_(); // a record speaks of the connect that carries it
    switch (u.af()) {
        case AF_INET:
        case AF_INET6:
            // Ensure hostname from URI is used for SNI
            return n_connect_in(u.af(), std::string(u.host()), u.u_port());
        case AF_UNIX:
            const auto path = std::string(u.path()) + std::string(u.host());
            return n_connect(endpoint().as_un(path.c_str()));
    }
    return fail_with_(EAFNOSUPPORT);
} catch (...) {
    return fail_with_(qb::io::socket_error_no_memory); // the URI's name could not be copied: an allocation
}

int
socket::n_connect_v4(std::string const &host, uint16_t port) noexcept {
    return n_connect_in(AF_INET, host, port);
}

int
socket::n_connect_v6(std::string const &host, uint16_t port) noexcept {
    return n_connect_in(AF_INET6, host, port);
}

int
socket::n_connect_un(std::filesystem::path const &path) noexcept {
    begin_connect_(); // a record speaks of the connect that carries it, one whose name is refused too
    endpoint at;
    return qb::detail::unix_address(path, at) ? n_connect(at) : -1;
}

// TLS has its own end of stream, the close_notify alert: a peer that reads the TCP FIN without it cannot tell a stream
// its sender ended from one something cut, and OpenSSL 3 reports that as an error. Every close of this socket comes
// through here (Huly QB-1270). What is sent is OpenSSL's "fast shutdown": SSL_shutdown() called ONCE writes this
// side's alert and returns 0; the second call, which would read for the peer's, is never made -- the close is never
// held for it. A socket that cannot take the alert now (WANT_WRITE), or an SSL object still holding a record it could
// not write whole, answers -1: the close goes on without the alert, and nothing retries it.
//
// SSL_shutdown() also records this side's end of the session (SSL_SENT_SHUTDOWN), and that is what keeps a session
// resumable: SSL_free() discards the session of a connection whose flag is not set (ssl_clear_bad_session), so a
// session saved with get_session() no longer resumed once its connection's socket was destroyed or assigned -- every
// close since SSL_shutdown() left disconnect(), the quiet-shutdown mode set at connect notwithstanding (it only told
// THAT call to set the flags and send nothing). The flag is therefore set on the paths that send no alert too, and
// before an SSL object is freed (release_ssl_).
bool
socket::end_session_(session_end how) noexcept {
    SSL *const ssl = _ssl_handle.get();
    // No session is established (nothing to end), a fatal error ended it (OpenSSL forbids SSL_shutdown() there, has
    // dropped the session and sent the alert the error called for), or a handshake message is in flight -- a
    // renegotiation, a TLS 1.3 post-handshake message still arriving -- where OpenSSL refuses the call too.
    if (!ssl || SSL_in_init(ssl))
        return false;
    const int state = SSL_get_shutdown(ssl);
    if (state & SSL_SENT_SHUTDOWN)
        return false; // once: this side's end is recorded -- the alert sent, or the session ended without one
    // Only through the descriptor this socket still owns: a number it closed or gave away may name another connection
    // by now (compared as descriptors: the `int` OpenSSL keeps is widened, never the descriptor narrowed). A stream
    // marked cut says nothing at its end. A peer that ended the session itself IS answered: each side sends its alert
    // before it closes its sending direction (RFC 8446 6.1), and OpenSSL's state is the judge of what the peer did --
    // its close_notify read leaves the session open for ours; its bare EOF or a fatal alert stopped above, and a reset
    // read() or write() met recorded this side's end then (SSL_ERROR_SYSCALL: no SSL_shutdown() may follow it).
    // A close never blocks: a socket still in blocking mode would wait for room in a full send buffer. It is made
    // non-blocking first, and left so: the connection is over; where the system refuses, the alert is not written.
    // close_notify() alone leaves the mode to its caller, who may go on reading.
    if (how == session_end::quiet || _stream_cut || !is_open() || static_cast<::socket_type>(SSL_get_wfd(ssl)) != native_handle()
        || (how == session_end::closing && test_nonblocking() != 1 && set_nonblocking(true) != 0)) {
        SSL_set_shutdown(ssl, state | SSL_SENT_SHUTDOWN);
        return false;
    }
    // In OpenSSL's own quiet-shutdown mode (the application's, on its handle or its context) SSL_shutdown() records
    // both ends and writes nothing.
    const bool silent = SSL_get_quiet_shutdown(ssl) != 0;
    // What a refused write raises is dropped: the queue is left as the connection's own errors left it.
    ERR_set_mark();
    const int sent = SSL_shutdown(ssl);
    ERR_pop_to_mark();
    // -1: the socket did not take the alert. 0: written, the peer's not awaited. 1: written, and the peer's own had
    // been read before -- this side's answer.
    return !silent && sent >= 0;
}

int
socket::disconnect() noexcept {
    static_cast<void>(end_session_(session_end::closing));
    _connected = false;
    return tcp::socket::disconnect();
}

bool
socket::close_notify() noexcept {
    return end_session_(session_end::notify);
}

void
socket::quiet_shutdown() noexcept {
    static_cast<void>(end_session_(session_end::quiet));
}

void
socket::mark_cut() noexcept {
    _stream_cut = true;
}

socket_type
socket::release_handle() noexcept {
    if (_ssl_handle)
        SSL_set_bio(_ssl_handle.get(), nullptr, nullptr); // frees the socket BIO; BIO_NOCLOSE: the descriptor stays open
    _connected        = false;
    _read_wants_write = write_first::first_step;
    _write_wants_read = false;
    _handshake_retry  = false;
    return tcp::socket::release_handle();
}

int
socket::read(void *data, std::size_t size) noexcept {
    if (!_ssl_handle)
        return fail_with_(ENOTCONN);
    if (size > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        size = static_cast<std::size_t>(std::numeric_limits<int>::max());
    auto ret = handCheck();
    if (ret == 1) {
        empty_error_queue();               // so that SSL_get_error() is reliable (see handCheck)
        qb::io::socket::set_last_errno(0); // and the system error: what an arm reads is this read's own (Huly QB-1284)
        ret = SSL_read(ssl_handle(), data, static_cast<int>(size));
        // Whatever this read answers, data included: set again below when it must write first -- a component whose reading
        // is suspended asks it later, to tell a read that waits to write from a suspension (io<>::tls_took_nothing()).
        _read_wants_write = write_first::no;
        if (ret > 0)
            return ret;
        const auto err = SSL_get_error(ssl_handle(), ret);
        if (err == SSL_ERROR_ZERO_RETURN) {
            // SSL_ERROR_ZERO_RETURN: peer sent close_notify, clean SSL shutdown -- the one clean end of a read. A read of
            // 0 OpenSSL answers anything else -- the stream cut, OpenSSL 3's unexpected EOF -- is an error, below.
            // The underlying TCP socket is now at EOF; epoll will keep reporting EV_READ
            // indefinitely if we return 0 (which io::on() treats as "no data, no error").
            // Return -1 to signal connection termination and trigger dispose() -- with no error, as
            // tcp::socket::read() reports an EOF: once the peer's close_notify is read OpenSSL answers every read
            // at once, with no system call, and a would-block an earlier call left would read as "nothing yet" to
            // the io layer, for ever on a descriptor that stays readable (Huly QB-1270).
            // A clean end reads no slot: no call of this read failed, whatever an earlier one left.
            qb::io::socket::set_last_errno(0);
            return -1;
        }
        switch (err) {
            case SSL_ERROR_WANT_READ:
                return 0; // Non-blocking, no data ready; not an error
            case SSL_ERROR_WANT_WRITE:
                break; // the read must write first, and the socket cannot take that write now: below
            case SSL_ERROR_SYSCALL:
                // A socket error -- a reset: OpenSSL forbids SSL_shutdown() on the connection from here, so this
                // side's end is recorded without the alert, which nobody would read (Huly QB-1270). Not one the io
                // layer tries again after (not_send_error(): a would-block, EINTR, ENOBUFS): the stream goes on, where
                // OpenSSL lets it. OpenSSL 4 ends the session on one its receive met (measured, 4.1.0) -- its error
                // state, which SSL_state_string() names "SSLERR" --, and a read made again would fail with an earlier
                // call's error: reported aborted instead. OpenSSL's state is the judge, not its version: OpenSSL 3 keeps
                // the session, and so does OpenSSL 4 where the error met a handshake message's write.
                if (const int e = qb::io::socket::get_last_errno(); !qb::io::socket::not_send_error(e)) {
                    if (e == 0) [[unlikely]] // no system error set: OpenSSL's, or one it could not say -- never a clean end
                        record_failure_(err);
                    quiet_shutdown();
                    if (e == 0) [[unlikely]]
                        qb::io::socket::set_last_errno(qb::io::ssl::failure_marker);
                    return -1;
                }
                if (ended_by_openssl(ssl_handle())) {
                    qb::io::socket::set_last_errno(tls_session_aborted);
                    return -1;
                }
                // Kept: the error may have met the read's own handshake write or its receive (a receive can fail with
                // WSAENOBUFS too), and OpenSSL does not say which -- from 3.2 its record layer clears SSL_want_write() on
                // such an error: the read is made again when the socket can take a write, at once on a socket that can.
                // An error that persists is made again as the write path makes a write again after it. ENOBUFS taken for
                // a reset ended a connection OpenSSL let go on.
                break;
            case SSL_ERROR_SSL:
                // A TLS error of this read -- a bad record, a decode error, the stream cut without the peer's
                // close_notify (OpenSSL's "unexpected eof while reading") -- is told as one, never a clean end:
                // OpenSSL queued it, its queue emptied before the read.
                if (ERR_peek_error() != 0) [[unlikely]] {
                    record_failure_(err);
                    static_cast<void>(leave_by_alert_());
                    qb::io::socket::set_last_errno(qb::io::ssl::failure_marker);
                    return -1;
                }
                // OpenSSL 4 refuses a read of a session it ended with no system call and nothing queued (4.1.0, measured): the
                // first failure's value when this socket recorded one -- a read made again tells what the first told --, else
                // (an error met elsewhere, as by a lingering close's alert) the session aborted. OpenSSL 3 answers SSL_ERROR_SYSCALL
                // there (3.0.13, 3.5.9: the arm above): dead on 3.x, held on 4 by AReadOfASessionOpenSslEndedIsToldAnErrorNeverACleanEnd.
                if (const int e = qb::io::socket::get_last_errno(); e == 0 || qb::io::socket::not_recv_error(e))
                    qb::io::socket::set_last_errno(tls_failure() ? qb::io::ssl::failure_marker : tls_session_aborted);
                return -1;
            default:
                // An answer this read does not handle -- a call OpenSSL suspended for a callback qb never resumes -- is
                // told as one, never with whatever the thread's error held.
                record_failure_(err);
                qb::io::socket::set_last_errno(qb::io::ssl::failure_marker);
                return -1;
        }
    } else if (ret != 0 || !handshake_wants_write()) {
        return ret; // handCheck(): -1, a handshake error; 0, a handshake step in progress that waits for the peer
    }
    // The read must WRITE before it can read -- a handshake message answering what it read, or a handshake flight
    // this read drives (a server's own) -- and the socket cannot take that write now (Huly QB-1270). The peer usually
    // waits for that message: a read made again on readability alone would wait for ever, and the connection stall.
    // "Try again", as a socket that would block says it, and read_wants_write(): the caller reads again when the
    // socket can take a write.
    _read_wants_write = write_first::refused;
    qb::io::socket::set_last_errno(EWOULDBLOCK);
    return -1;
}

int
socket::write(const void *data, std::size_t size) noexcept {
    if (!_ssl_handle)
        return fail_with_(ENOTCONN);
    if (size > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        size = static_cast<std::size_t>(std::numeric_limits<int>::max());
    auto ret = handCheck();
    if (ret == 1) {
        empty_error_queue(); // so that SSL_get_error() is reliable (see handCheck)
        qb::io::socket::set_last_errno(0);
        ret = SSL_write(ssl_handle(), data, static_cast<int>(size));
        // The system error cleared before it: what is read after the write is its own, or none.
        // Consult SSL_get_error for ret <= 0, not just ret < 0. The io layer writes only when size > 0 --
        // stream::write() returns before handing it an empty buffer (Huly QB-1176) -- where SSL_write() returns 0 to
        // signal a failed write (connection closed / SSL_ERROR_ZERO_RETURN / SSL_ERROR_SYSCALL). The previous
        // `ret < 0` let a 0 fall through as "0 bytes written", leaving the io write loop to spin on EV_WRITE.
        if (ret <= 0) {
            auto err = SSL_get_error(ssl_handle(), ret);
            switch (err) {
                case SSL_ERROR_WANT_WRITE:
                    _write_wants_read = false;
                    return 0;
                case SSL_ERROR_WANT_READ:
                    // A handshake message to read first -- a renegotiation in progress: the write waits for the PEER,
                    // not for room in the socket (write_wants_read(), Huly QB-1270).
                    _write_wants_read = true;
                    return 0;
                case SSL_ERROR_SYSCALL:
                    // A socket error, as after a read's: no alert may follow it (Huly QB-1270) -- unless the io layer
                    // writes again after it (not_send_error(): ENOBUFS, an EINTR OpenSSL does not retry itself), and the
                    // stream goes on where OpenSSL lets it, or is reported aborted where OpenSSL ended the session.
                    if (const int e = qb::io::socket::get_last_errno(); !qb::io::socket::not_send_error(e)) {
                        if (e == 0) [[unlikely]] // no system error set -- cleared before the write: never a clean end
                            record_failure_(err);
                        quiet_shutdown();
                        if (e == 0) [[unlikely]]
                            qb::io::socket::set_last_errno(qb::io::ssl::failure_marker);
                    } else if (ended_by_openssl(ssl_handle()))
                        qb::io::socket::set_last_errno(tls_session_aborted);
                    return -1;
                case SSL_ERROR_ZERO_RETURN: // a socket write refused after the peer's close_notify, on OpenSSL 3.0 (below)
                case SSL_ERROR_SSL:
                    // A TLS error of the write's own -- OpenSSL queued it, this side's close_notify not sent -- is told
                    // as one. A refusal after this side's end stays a write after a shutdown, below.
                    if (err == SSL_ERROR_SSL && !(SSL_get_shutdown(ssl_handle()) & SSL_SENT_SHUTDOWN) && ERR_peek_error() != 0) [[unlikely]] {
                        record_failure_(err);
                        static_cast<void>(leave_by_alert_());
                        qb::io::socket::set_last_errno(qb::io::ssl::failure_marker);
                        return -1;
                    }
                    // OpenSSL refuses a write after this side's close_notify, or once it ended the session (OpenSSL 4), before
                    // any system call, with no error of its own: that, and a "try again" written again for ever, is told as a
                    // write after a shutdown, what the socket answered before 3.4 (Huly QB-1270). A socket write refused after
                    // the PEER's close_notify ends here on OpenSSL 3.0 -- its record layer queues no system error, and
                    // SSL_get_error() then answers ZERO_RETURN --: the socket's error kept, the reset its cause, and this
                    // side's end recorded as the SYSCALL arm records it -- no alert may follow a write the socket refused,
                    // whichever arm OpenSSL's version answers it with (QB-1284).
                    if (const int e = qb::io::socket::get_last_errno(); e == 0 || qb::io::socket::not_send_error(e))
                        qb::io::socket::set_last_errno(tls_write_after_shutdown);
                    else {
                        quiet_shutdown();
                        qb::io::socket::set_last_errno(e);
                    }
                    return -1;
                default:
                    // An answer this write does not handle -- a call OpenSSL suspended for a callback qb never resumes:
                    // told as one, never the error cleared before it, a clean end.
                    record_failure_(err);
                    qb::io::socket::set_last_errno(qb::io::ssl::failure_marker);
                    return -1;
            }
        }
    } else if (ret == 0) {
        // A handshake still in progress (handCheck() 0): what its step waits for -- the peer's next message, or room
        // in the socket for this side's.
        _write_wants_read = !handshake_wants_write();
    }
    return ret;
}

[[nodiscard]] SSL *
socket::ssl_handle() const noexcept {
    return _ssl_handle.get();
}

qb::io::ssl::Certificate
socket::get_peer_certificate_details() const {
    if (!_connected || !_ssl_handle) {
        return {};
    }
    return qb::io::ssl::get_certificate(_ssl_handle.get());
}

std::vector<unsigned char>
socket::tls_server_end_point() const {
    if (!_ssl_handle)
        return {};
    const qb::detail::openssl_ptr<X509> cert{SSL_get_peer_certificate(ssl_handle())};
    if (!cert)
        return {};
    std::vector<unsigned char> out;
    // RFC 5929 §4.1: the digest of the signature as OpenSSL reads it (RSA-PSS names it in its parameters: QB-1283), else its OID's.
    int        md_nid = NID_undef;
    const bool read   = X509_get_signature_info(cert.get(), &md_nid, nullptr, nullptr, nullptr) == 1
                        || OBJ_find_sigid_algs(X509_get_signature_nid(cert.get()), &md_nid, nullptr) == 1;
    if (md_nid == NID_md5 || md_nid == NID_sha1)
        md_nid = NID_sha256; // upgraded. No digest of its own (Ed25519, Ed448), an algorithm neither reading knows: NO hash
    if (const EVP_MD *md = read && md_nid != NID_undef ? EVP_get_digestbynid(md_nid) : nullptr) {
        unsigned char buf[EVP_MAX_MD_SIZE];
        unsigned int  len = 0;
        if (X509_digest(cert.get(), md, buf, &len) == 1)
            out.assign(buf, buf + len);
    }
    return out;
}

std::string
socket::get_negotiated_cipher_suite() const {
    if (!_connected || !_ssl_handle) {
        return "";
    }
    const char *cipher_name = SSL_get_cipher_name(_ssl_handle.get());
    return cipher_name ? std::string(cipher_name) : "";
}

std::string
socket::get_negotiated_tls_version() const {
    if (!_connected || !_ssl_handle) {
        return "";
    }
    const char *tls_version = SSL_get_version(_ssl_handle.get());
    return tls_version ? std::string(tls_version) : "";
}

std::string
socket::get_alpn_selected_protocol() const {
    if (!_connected || !_ssl_handle) {
        return "";
    }
    const unsigned char *data = nullptr;
    unsigned int         len  = 0;
    SSL_get0_alpn_selected(_ssl_handle.get(), &data, &len);
    if (data && len > 0) {
        return std::string(reinterpret_cast<const char *>(data), len);
    }
    return "";
}

std::string
socket::get_last_ssl_error_string() const {
    if (!_ssl_handle) {
        return "No SSL handle";
    }
    if (OPENSSL_init_crypto(0, nullptr) != 1) // its strings gone, its queue with them (Huly QB-1284): nothing to read
        return "OpenSSL is torn down: no error string";
    // A refused set-up leaves nothing in the queue: its reason is the record's (Huly QB-1395).
    const bool    refused  = _read_wants_write == write_first::not_set_up && _failure_kind == failure_openssl;
    unsigned long err_code = refused ? static_cast<unsigned int>(_failure_value) : ERR_peek_last_error();
    if (err_code == 0) {
        return "No SSL error in queue";
    }
    char err_buf[256];
    ERR_error_string_n(err_code, err_buf, sizeof(err_buf));
    return std::string(err_buf);
}

bool
socket::disable_session_resumption() noexcept {
    if (_ssl_handle) {
        SSL_set_options(_ssl_handle.get(), SSL_OP_NO_TICKET | SSL_OP_NO_SESSION_RESUMPTION_ON_RENEGOTIATION);
        SSL_set_session(_ssl_handle.get(), nullptr);
        return true;
    }
    // No SSL yet (a socket built from an ssl::Context mints it at connect): defer to
    // apply_pending_client_settings(), and drop any pending session — disabling resumption and resuming a
    // session are mutually exclusive, so the last of the two calls wins.
    _pending_disable_resumption = true;
    _pending_session.reset();
    return true;
}

bool
socket::request_ocsp_stapling(bool enable) noexcept {
    if (_ssl_handle) {
        // false withdraws THIS connection's request -- never the context's: a client whose context judges the
        // staple (Context::on_ocsp_response asks for one on every connection) would otherwise send no
        // status_request, and OpenSSL calls the status callback only for a connection that asked, so the
        // context's verdict would be skipped, not failed. -1 is OpenSSL's "nothing" (see on_ocsp_response).
        // Huly QB-309.
        SSL *const ssl       = _ssl_handle.get();
        const bool requested = enable || SSL_CTX_get_tlsext_status_type(SSL_get_SSL_CTX(ssl)) == TLSEXT_STATUSTYPE_ocsp;
        return SSL_set_tlsext_status_type(ssl, requested ? TLSEXT_STATUSTYPE_ocsp : -1) == 1;
    }
    // No SSL yet (a socket built from an ssl::Context mints it at connect): defer the request to
    // apply_pending_client_settings().
    _pending_request_ocsp = enable;
    return true;
}

std::vector<qb::io::ssl::Certificate>
socket::get_peer_certificate_chain() const {
    std::vector<qb::io::ssl::Certificate> chain_info;
    if (!_connected || !_ssl_handle) {
        return chain_info;
    }

    STACK_OF(X509) *cert_stack = SSL_get_peer_cert_chain(_ssl_handle.get());
    if (!cert_stack) {
        return chain_info;
    }

    for (int i = 0, count = sk_X509_num(cert_stack); i < count; ++i)
        if (X509 *cert = sk_X509_value(cert_stack, i)) // borrowed: the session keeps its chain
            chain_info.push_back(qb::io::ssl::certificate_details(cert));
    return chain_info;
}

qb::io::ssl::Session
socket::get_session() const noexcept {
    qb::io::ssl::Session sess_obj{};
    if (!_connected || !_ssl_handle) {
        return sess_obj;
    }
    sess_obj._session_handle = SSL_get1_session(_ssl_handle.get()); // SSL_get1_session increments ref count
    return sess_obj;
}

bool
socket::set_session(qb::io::ssl::Session &session) noexcept {
    if (!session.is_valid())
        return false;
    if (_ssl_handle)
        return SSL_set_session(_ssl_handle.get(), session._session_handle) == 1;
    // No SSL yet (a socket built from an ssl::Context mints it lazily at connect): defer the session,
    // taking our own reference, and apply it in apply_pending_client_settings() after SSL_new — so
    // resume()/set_session() honor their "call before connecting" contract on a Context socket instead
    // of silently dropping the session (which would produce a full, non-resumed handshake).
    SSL_SESSION_up_ref(session._session_handle);
    _pending_session.reset(session._session_handle);
    _pending_disable_resumption = false; // resuming a session and disabling resumption are mutually exclusive
    return true;
}

bool
socket::request_client_post_handshake_auth() noexcept {
    if (!_connected || !_ssl_handle)
        return false;

#if OPENSSL_VERSION_NUMBER >= 0x10101000L // SSL_verify_client_post_handshake available from 1.1.1
    // Check if it's TLS 1.3
    if (SSL_version(_ssl_handle.get()) != TLS1_3_VERSION) {
        return false; // PHA is a TLS 1.3 feature
    }
    if (SSL_verify_client_post_handshake(_ssl_handle.get()) == 1) {
        return true;
    }
    return false;
#else
    return false; // Feature not available
#endif
}

bool
socket::set_sni_hostname(const std::string &hostname) noexcept {
    if (hostname.empty())
        return false;

    return keep_setting(_pending_sni_hostname, hostname) && (!_ssl_handle || apply_sni_hostname(_ssl_handle.get(), _pending_sni_hostname));
}

bool
socket::set_alpn_protocols(const std::vector<std::string> &protocols) noexcept {
    if (protocols.empty())
        return false;

    return keep_setting(_pending_alpn_protocols, protocols)
           && (!_ssl_handle || apply_alpn_protocols(_ssl_handle.get(), _pending_alpn_protocols));
}

bool
socket::set_verify_callback(int (*callback)(int, X509_STORE_CTX *), int verification_mode) noexcept {
    if (!_ssl_handle)
        return false;
    SSL_set_verify(_ssl_handle.get(), verification_mode, callback);
    return true; // SSL_set_verify does not return a success/failure for the SSL object itself.
}

bool
socket::set_verify_depth(int depth) noexcept {
    if (!_ssl_handle)
        return false;
    SSL_set_verify_depth(_ssl_handle.get(), depth);
    return true; // SSL_set_verify_depth does not return a success/failure.
}

void
socket::set_insecure() noexcept {
    _verify_peer = false;
    // If a handle already exists (e.g. user called init() before connecting),
    // drop verification immediately so a subsequent handshake does not enforce it.
    if (_ssl_handle)
        SSL_set_verify(_ssl_handle.get(), SSL_VERIFY_NONE, nullptr);
}

bool
socket::verify_peer() const noexcept {
    return _verify_peer;
}

const qb::io::ssl::Context &
socket::context() const noexcept {
    return _ctx;
}

socket &
socket::sni(std::string hostname) noexcept {
    set_sni_hostname(hostname);
    return *this;
}

socket &
socket::alpn(std::vector<std::string> protocols) noexcept {
    set_alpn_protocols(protocols);
    return *this;
}

socket &
socket::resume(qb::io::ssl::Session session) noexcept {
    set_session(session);
    return *this;
}

socket &
socket::insecure() noexcept {
    set_insecure();
    return *this;
}

// What ended the stream, when TLS did (Boost.Asio's mapping). For `SSL_ERROR_SSL` and
// `SSL_ERROR_SYSCALL`: the error the SSL library raised for the call, else its first -- the queue is emptied before
// each call (Huly QB-1284) --, a truncation for its "unexpected eof while reading" (OpenSSL 3 reports a stream cut
// without the peer's close_notify so, unless an application set SSL_OP_IGNORE_UNEXPECTED_EOF, which makes it the clean
// end it asked for), or, nothing queued, a system error OpenSSL saw with none set. For the peer's proper end inside the
// handshake (`SSL_ERROR_ZERO_RETURN`), `handshake_not_completed`; for any other answer, `unexpected_result`.
// Three integers, no string: the message is built when asked (`tls_failure_message()`). Its caller leaves
// the thread's error at the marker once nothing else can change it.
QB_NOINLINE QB_COLD void
socket::record_failure_(int const answer) noexcept {
    if (_failure_kind != failure_none)
        return; // the first is the cause: OpenSSL 3 answers a call made again SSL_ERROR_SYSCALL, nothing queued
    _failure_kind   = failure_stream;
    _failure_detail = 0;
    if (answer == SSL_ERROR_ZERO_RETURN) {
        // Which proper end: the peer's close_notify, or -- the application having set SSL_OP_IGNORE_UNEXPECTED_EOF -- its
        // end of stream, which OpenSSL answers the same; the socket BIO says whether it met the end of its stream
        // (BIO_eof()), 0 as surely as 1. A read BIO that is not a socket's says neither surely.
        _failure_value = static_cast<int>(qb::io::ssl::error::handshake_not_completed);
        if (BIO *const rbio = _ssl_handle ? SSL_get_rbio(_ssl_handle.get()) : nullptr;
            rbio && (SSL_get_options(_ssl_handle.get()) & SSL_OP_IGNORE_UNEXPECTED_EOF) != 0)
            _failure_detail = BIO_eof(rbio) == 1 ? 1 : BIO_method_type(rbio) == BIO_TYPE_SOCKET ? 0 : 2;
        return;
    }
    if (answer != SSL_ERROR_SSL && answer != SSL_ERROR_SYSCALL) {
        _failure_value  = static_cast<int>(qb::io::ssl::error::unexpected_result);
        _failure_detail = static_cast<std::int16_t>(answer); // a small enumerator of OpenSSL's
        return;
    }
    const unsigned long raised = ssl_library_reason(); // the SSL library's: not another library's before it, no wrapper after it
    const unsigned long first  = raised != 0 ? raised : ERR_peek_error();
    if (first == 0 || (ERR_SYSTEM_ERROR(first) && ERR_GET_REASON(first) == 0)) {
        _failure_value = static_cast<int>(qb::io::ssl::error::unspecified_system_error); // OpenSSL 4 queues a 0 for one (measured)
    } else if (ERR_SYSTEM_ERROR(first)) {
        _failure_kind  = failure_system; // the system's, as OpenSSL saw it
        _failure_value = ERR_GET_REASON(first);
    } else if (ERR_GET_LIB(first) == ERR_LIB_SSL && ERR_GET_REASON(first) == SSL_R_UNEXPECTED_EOF_WHILE_READING) {
        _failure_value = static_cast<int>(qb::io::ssl::error::stream_truncated);
    } else {
        _failure_kind  = failure_openssl;
        _failure_value = static_cast<int>(first);
        if (ERR_GET_LIB(first) == ERR_LIB_SSL && ERR_GET_REASON(first) == SSL_R_CERTIFICATE_VERIFY_FAILED && _ssl_handle) {
            const long result = SSL_get_verify_result(_ssl_handle.get()); // the verification's own reason: a small X509_V_ERR_*
            _failure_detail   = result > 0 && result <= INT16_MAX ? static_cast<std::int16_t>(result) : std::int16_t{0};
        }
    }
}

// OpenSSL ended the session, and not on an alert it read, whose reasons are the alerts' numbers from
// SSL_AD_REASON_OFFSET up. An error it goes on after -- a write not made again as it was -- wrote no alert; nor does one
// met once this side has ended its stream (SSL_SENT_SHUTDOWN): the close_notify was its last word.
QB_NOINLINE QB_COLD bool
socket::its_alert_is_the_last_word_() const noexcept {
    const auto code = static_cast<unsigned int>(_failure_value);
    return set_up_() && ended_by_openssl(_ssl_handle.get()) && !(SSL_get_shutdown(_ssl_handle.get()) & SSL_SENT_SHUTDOWN)
           && (ERR_GET_LIB(code) != ERR_LIB_SSL || ERR_GET_REASON(code) < SSL_AD_REASON_OFFSET);
}

// The alert OpenSSL wrote is the peer's to read, and the peer may still be sending: over TLS 1.3 a client is done before
// its server has judged it, a client that refuses its server has the rest of the server's flight unread, and an
// established connection has data on its way. A socket shut both ways with octets unread, or to come, resets the
// connection: Windows then drops the alert the peer has not read, and the peer's next write fails on every system. The
// sending side alone is shut; the loop of the io object closes the descriptor after the peer (Huly QB-1414, QB-1426).
QB_NOINLINE QB_COLD bool
socket::leave_by_alert_() noexcept {
    if (!ended_by_its_alert_())
        return false;
    // Non-blocking, as disconnect() makes it: the connection is over, and nothing waits. Where the system refuses, nothing is read.
    qb::io::async::detail::end_sending(native_handle(), test_nonblocking() == 1 || set_nonblocking(true) == 0);
    return true;
}

// A handshake that did not complete: the error of the call that failed is read BEFORE the close
// and set again AFTER it -- `disconnect()` is a `shutdown()`, which fails with ENOTCONN on macOS after the peer's FIN or
// its reset, and the object kept that as the read's own. A socket error keeps its own: a reset is ECONNRESET, on both
// sides. One OpenSSL kept no session for -- the retry the arm above makes was not made -- is the session aborted, as in
// read(). Anything else is recorded: OpenSSL's error, a system error it saw with none set, the peer's proper end before
// the handshake completed, an answer qb does not resume.
QB_NOINLINE QB_COLD int
socket::handshake_failed_(int const answer) noexcept {
    int told = qb::io::socket::get_last_errno();
    // A handshake the SSL library refused is told its reason whatever SSL_get_error() made of a system error queued
    // before it, and whatever the alert's own write did (a peer gone: EPIPE) -- a refused certificate is no broken pipe
    // (Huly QB-1284). Read here, then again by record_failure_(): the reader puts the queue back as it was, so the second
    // read is the first's, never a stale one.
    if (answer == SSL_ERROR_SYSCALL && told != 0 && ssl_library_reason() == 0) {
        if (qb::io::socket::not_send_error(told)) // held by reading: OpenSSL ends no handshake on it here (QB-1284)
            told = tls_session_aborted;
    } else {
        record_failure_(answer);
        told = qb::io::ssl::failure_marker;
    }
    if (!leave_by_alert_())
        disconnect();
    qb::io::socket::set_last_errno(told);
    return -1;
}

std::error_code
socket::tls_failure() const noexcept {
    switch (_failure_kind) {
        case failure_system:
            return {_failure_value, std::system_category()};
        case failure_stream:
            return {_failure_value, qb::io::ssl::stream_category()};
        case failure_openssl:
            return {_failure_value, qb::io::ssl::openssl_category()};
        default:
            return {};
    }
}

namespace {

/// An answer of `SSL_get_error()` qb does not handle, spelled for a message.
const char *
ssl_error_name(int answer) noexcept {
    switch (answer) {
        case SSL_ERROR_WANT_X509_LOOKUP:
            return "SSL_ERROR_WANT_X509_LOOKUP";
        case SSL_ERROR_WANT_CONNECT:
            return "SSL_ERROR_WANT_CONNECT";
        case SSL_ERROR_WANT_ACCEPT:
            return "SSL_ERROR_WANT_ACCEPT";
#ifdef SSL_ERROR_WANT_ASYNC
        case SSL_ERROR_WANT_ASYNC:
            return "SSL_ERROR_WANT_ASYNC";
#endif
#ifdef SSL_ERROR_WANT_ASYNC_JOB
        case SSL_ERROR_WANT_ASYNC_JOB:
            return "SSL_ERROR_WANT_ASYNC_JOB";
#endif
#ifdef SSL_ERROR_WANT_CLIENT_HELLO_CB
        case SSL_ERROR_WANT_CLIENT_HELLO_CB:
            return "SSL_ERROR_WANT_CLIENT_HELLO_CB";
#endif
#ifdef SSL_ERROR_WANT_RETRY_VERIFY
        case SSL_ERROR_WANT_RETRY_VERIFY:
            return "SSL_ERROR_WANT_RETRY_VERIFY";
#endif
        default:
            return "an answer qb does not know";
    }
}

} // namespace

// Built when asked, from the record alone: OpenSSL's static reason for a code, the verification's own, qb's words for
// its own values. An allocation that fails gives the empty message: the end is told all the same.
std::string
socket::tls_failure_message() const noexcept try {
    switch (_failure_kind) {
        case failure_system:
            return std::system_category().message(_failure_value);
        case failure_openssl: {
            const auto code = static_cast<unsigned long>(static_cast<unsigned int>(_failure_value));
            // OpenSSL's reason while OpenSSL is up, "qb.ssl error <code>" after its teardown: the category's (QB-1284)
            std::string out = qb::io::ssl::openssl_category().message(_failure_value);
            if (_failure_detail != X509_V_OK && ERR_GET_LIB(code) == ERR_LIB_SSL && ERR_GET_REASON(code) == SSL_R_CERTIFICATE_VERIFY_FAILED)
                out.append(": ").append(X509_verify_cert_error_string(_failure_detail));
            return out;
        }
        case failure_stream:
            switch (static_cast<qb::io::ssl::error>(_failure_value)) {
                case qb::io::ssl::error::stream_truncated: { // OpenSSL's reason for it while OpenSSL is up, else qb's words
                    std::string reason =
                        qb::io::ssl::openssl_category().message(static_cast<int>(ERR_PACK(ERR_LIB_SSL, 0, SSL_R_UNEXPECTED_EOF_WHILE_READING)));
                    if (reason.rfind("qb.ssl error", 0) != 0) // the category's text for no reason (Huly QB-1284)
                        return reason;
                    break;
                }
                case qb::io::ssl::error::unexpected_result:
                    return std::string("unexpected result: SSL_get_error() answered ") + ssl_error_name(_failure_detail) + " ("
                           + std::to_string(_failure_detail) + "), which qb does not resume";
                case qb::io::ssl::error::handshake_not_completed:
                    return _failure_detail == 0   ? "handshake not completed: the peer's close_notify"
                           : _failure_detail == 1 ? "handshake not completed: the peer's end of stream (SSL_OP_IGNORE_UNEXPECTED_EOF)"
                                                  : "handshake not completed: the peer's close_notify or its end of stream "
                                                    "(SSL_OP_IGNORE_UNEXPECTED_EOF)";
                case qb::io::ssl::error::setup_failed: // built when asked: no string enters the record
                    if (_failure_detail == setup_session_refused)
                        return "the TLS setup was refused before any handshake: OpenSSL refused the session object";
                    if (_failure_detail == setup_setting_refused)
                        return "the TLS setup was refused before any handshake: OpenSSL refused a pending setting (SNI or ALPN)";
                    // The context is not usable: its own reason, where this socket still holds it; the socket a connector
                    // hands back holds none.
                    if (_ctx.native() != nullptr)
                        return "the TLS setup was refused before any handshake: its context is not usable: " + _ctx.error();
                    return "the TLS setup was refused before any handshake: its context is not usable (Context::error() holds "
                           "the reason)";
                default:
                    break;
            }
            return qb::io::ssl::stream_category().message(_failure_value);
        default:
            return {};
    }
} catch (...) {
    return {}; // out of memory: the code alone
}

// The move assignment's, from an empty socket: one list of members, the record left behind cleared there. Defined
// here, after the record's functions, so that it moved none of the lines the documentation cites.
socket::socket(socket &&rhs)
    : socket() {
    *this = std::move(rhs);
}

// Where a connect begins -- every connect entry above, and the async connector's run() for a STARTTLS connect, which
// reaches this socket only at its upgrade: the record of an earlier connection, kept after its end, is cleared, so that
// a failure told with the connect's socket is that connect's own.
void
socket::begin_connect_() noexcept {
    _failure_kind   = failure_none;
    _failure_value  = 0;
    _failure_detail = 0;
}

namespace {
/// A BIO that speaks through the descriptor `closing` speaks through none from here. One of the program's that does -- made
/// with BIO_CLOSE -- does not close it: this socket does, once.
void
let_go_of(BIO *const way, ::socket_type const closing) noexcept {
    BIO *const through = way ? BIO_find_type(way, BIO_TYPE_DESCRIPTOR) : nullptr;
    int        number  = -1;
    if (!through || BIO_get_fd(through, &number) < 0 || static_cast<::socket_type>(number) != closing)
        return;
    static_cast<void>(BIO_set_close(through, BIO_NOCLOSE));
    BIO_set_fd(through, -1, BIO_NOCLOSE);
}
} // namespace

// The number of a closed descriptor is the system's, which may give it to another connection at once. OpenSSL kept it: a
// read() or a write() made after the close, or after a connect that was refused, went to that connection. Taken off here,
// once, no call of the session has to ask: what is made after the close meets no descriptor, and is told so (EBADF,
// WSAENOTSOCK), as on a plain socket. What the session knows -- its peer, its cipher, the session to resume, octets it had
// decrypted -- stays, and so does a BIO that speaks through anything else, a pair in memory of the program's (Huly QB-1424).
void
socket::close(int const shut_how) noexcept {
    if (SSL *const ssl = _ssl_handle.get(); ssl && is_open()) {
        let_go_of(SSL_get_rbio(ssl), native_handle());
        let_go_of(SSL_get_wbio(ssl), native_handle());
    }
    tcp::socket::close(shut_how);
}

int
socket::setup_refused_(setup_refusal const how, unsigned long const reason) noexcept {
    if (_failure_kind == failure_none) { // the first failure is the cause
        // OpenSSL's reason when the refused step queued one, kept in "qb.ssl" whatever its library.
        _failure_kind  = reason != 0 ? failure_openssl : failure_stream;
        _failure_value = reason != 0 ? static_cast<int>(static_cast<unsigned int>(reason)) : static_cast<int>(qb::io::ssl::error::setup_failed);
        _failure_detail = how;
    }
    _read_wants_write = write_first::not_set_up;                 // the session waits for the next set-up
    disconnect();                                                // as a failed handshake ends it: shut down, the descriptor kept
    qb::io::socket::set_last_errno(qb::io::ssl::failure_marker); // after the teardown, whose answer is never read
    return -1;
}

int
socket::fail_with_(int const error) noexcept {
    qb::io::socket::set_last_errno(error);
    return -1;
}

int
socket::not_attached_() noexcept {
    // attach_socket() refused: a descriptor this socket does not hold (EBADF; WSAENOTSOCK on Windows), else the BIO it
    // could not make (ENOMEM; WSAENOBUFS) -- on Windows a handle past what a socket BIO holds keeps attach_socket()'s
    // own WSAEINVAL (Huly QB-1284).
#if defined(_WIN32)
    if (is_open() && native_handle() > static_cast<::socket_type>((std::numeric_limits<int>::max)()))
        return fail_with_(WSAEINVAL);
#endif
    return fail_with_(is_open() ? qb::io::socket_error_no_memory : qb::io::socket_error_not_a_socket);
}

} // namespace qb::io::tcp::ssl

// The length of an ASN1_STRING. OpenSSL 4.1 deprecates ASN1_STRING_length() for ASN1_STRING_get_length(), which
// returns the same length as a size_t and does not exist before 4.1. Declared at the top of the file and defined
// here, after every other function, so that adding it moved none of the lines the documentation cites.
static std::size_t
asn1_string_length(const ASN1_STRING *s) {
#if OPENSSL_VERSION_NUMBER >= 0x40100000L
    return ASN1_STRING_get_length(s);
#else
    return static_cast<std::size_t>(ASN1_STRING_length(s));
#endif
}
