/**
 * @file qb/io/tcp/ssl/socket.h
 * @brief Implementation of SSL/TLS sockets for secure TCP communication in the QB IO library.
 *
 * Secure TCP sockets over OpenSSL, client and server side. Requires OpenSSL to be linked and `QB_HAS_SSL` to be defined.
 * A free function of `qb::io::ssl` that OpenSSL refuses answers `false` or `nullptr` and leaves OpenSSL's reason in the
 * calling thread's error queue. `ERR_get_error()` takes the oldest entry there: call `ERR_clear_error()` before the
 * function, and what is read after it is its own, or nothing where OpenSSL refuses without a word.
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

#ifndef QB_IO_TCP_SSL_SOCKET_H_
#define QB_IO_TCP_SSL_SOCKET_H_
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>
#include "openssl_required.h" // <openssl/ssl.h>, or an #error without QB_HAS_SSL (Huly QB-1015)
#include <qb/system/time.h>
#include "../socket.h"
#include "context.h"
#include "error.h"

/**
 * @brief TLS on OpenSSL: functions that name OpenSSL's own objects, and the `Context` over them.
 *
 * What a refusal leaves in the thread's OpenSSL error queue (Huly QB-1395):
 *   - a call with no place of its own for the reason leaves it there, for its caller to read (`ERR_get_error()`): the
 *     functions below, and the settings of a `tcp::ssl::listener` or of a `tcp::ssl::socket`, which answer a `bool`, a
 *     null pointer or nothing. OpenSSL's entries stand above the program's. An argument qb refuses itself queues none,
 *     nor does what OpenSSL refuses without a word (an unknown group, a protocol version it does not know);
 *   - a call that tells the reason leaves no entry: a `Context` (`error()`), a client's set-up refused in its connect
 *     (`tls_failure()`), an accept (logged), the start of a QUIC session;
 *   - a call that is served leaves none.
 * The program's own entries stay, but where OpenSSL empties the queue itself: before it reads a certificate chain, and
 * once it loaded the system's authorities.
 *
 * A step of a session -- the handshake, a read, a write -- is judged by an empty queue, as OpenSSL asks: it empties the
 * queue first, the program's entries included, and one that fails, told by `tls_failure()` too, leaves what OpenSSL
 * queued until the next step.
 */
namespace qb::io::ssl {

/**
 * @brief Attach a native socket handle to an OpenSSL `SSL` object.
 * @ingroup SSL
 * @param ssl The SSL connection object.
 * @param native_socket The platform-native socket handle.
 * @return true on success, false on failure.
 * @details Centralizes the Windows `SOCKET` to OpenSSL `int` conversion. A descriptor already attached both ways is
 *          left as it is -- a handshake is polled through this, and every attach made a new BIO (Huly QB-1004).
 */
bool attach_socket(SSL *ssl, ::socket_type native_socket);

/**
 * @struct Certificate
 * @ingroup SSL
 * @brief Structure to hold essential SSL certificate information.
 * @details Contains common fields extracted from an X509 certificate.
 */
struct Certificate {
    std::string              subject;                   /**< The subject name of the certificate. */
    std::string              issuer;                    /**< The issuer name of the certificate. */
    int64_t                  version;                   /**< The version number of the certificate. */
    std::string              serial_number;             /**< The serial number of the certificate as a hex string. */
    int64_t                  not_before;                /**< Certificate validity start date (Unix timestamp). */
    int64_t                  not_after;                 /**< Certificate validity end date (Unix timestamp). */
    std::string              signature_algorithm;       /**< The signature algorithm used in the certificate. */
    std::vector<std::string> subject_alternative_names; /**< List of Subject Alternative Names (DNS, IP, etc.). */
};

/**
 * @brief Extract certificate information from an active SSL connection.
 * @ingroup SSL
 * @param ssl Pointer to the SSL connection structure (`SSL*`) from which to extract certificate details.
 * @return A `qb::io::ssl::Certificate` structure populated with the subject, issuer, and version
 *         of the peer's certificate. Returns an empty/default-initialized struct if no certificate
 *         is available or an error occurs.
 */
Certificate get_certificate(SSL *ssl);

/**
 * @brief Create an SSL context (`SSL_CTX`) configured for client-side SSL/TLS operations.
 * @ingroup SSL
 * @param method The SSL/TLS method to use (e.g., `TLS_client_method()`, `SSLv23_client_method()`).
 * @return Pointer to the newly created `SSL_CTX` on success, `nullptr` on failure.
 * @note The caller is responsible for freeing the returned `SSL_CTX` using `SSL_CTX_free()`.
 */
SSL_CTX *create_client_context(const SSL_METHOD *method);

/**
 * @brief Create an SSL context (`SSL_CTX`) configured for server-side SSL/TLS operations.
 * @ingroup SSL
 * @param method The SSL/TLS method to use (e.g., `TLS_server_method()`, `SSLv23_server_method()`).
 * @param cert_path Path to the server's PEM-encoded certificate chain: the leaf first, then the intermediates
 *                  a client needs to reach its trust anchor (every certificate of the file is presented).
 * @param key_path Path to the server's PEM-encoded private key file.
 * @return Pointer to the newly created `SSL_CTX` on success, `nullptr` on failure (e.g., if files cannot be loaded).
 * @note The caller is responsible for freeing the returned `SSL_CTX` using `SSL_CTX_free()`.
 */
SSL_CTX *create_server_context(const SSL_METHOD *method, std::filesystem::path cert_path, std::filesystem::path key_path);

/**
 * @brief Load CA certificates from a file for peer verification.
 * @ingroup SSL
 * @param ctx The SSL_CTX to configure.
 * @param ca_file_path Path to the PEM-encoded CA certificate file.
 * @return true on success, false on failure.
 */
bool load_ca_certificates(SSL_CTX *ctx, const std::filesystem::path &ca_file_path);

/**
 * @brief Load CA certificates from a directory for peer verification.
 * @ingroup SSL
 * @param ctx The SSL_CTX to configure.
 * @param ca_dir_path Path to the directory containing PEM-encoded CA certificates.
 *                   The directory must be prepared with `c_rehash` or equivalent.
 * @return true on success, false on failure.
 */
bool load_ca_directory(SSL_CTX *ctx, const std::filesystem::path &ca_dir_path);

/**
 * @brief Set the preferred cipher suites for TLS 1.2 and earlier.
 * @ingroup SSL
 * @param ctx The SSL_CTX to configure.
 * @param ciphers A string in OpenSSL cipher list format (e.g., "HIGH:!aNULL:!MD5").
 * @return true on success, false on failure.
 */
bool set_cipher_list(SSL_CTX *ctx, const std::string &ciphers);

/**
 * @brief Set the preferred cipher suites for TLS 1.3.
 * @ingroup SSL
 * @param ctx The SSL_CTX to configure.
 * @param ciphersuites A string in OpenSSL TLS 1.3 ciphersuite format (e.g., "TLS_AES_256_GCM_SHA384:TLS_CHACHA20_POLY1305_SHA256").
 * @return true on success, false on failure.
 */
bool set_ciphersuites_tls13(SSL_CTX *ctx, const std::string &ciphersuites);

/**
 * @brief Set the minimum and maximum TLS protocol versions.
 * @ingroup SSL
 * @param ctx The SSL_CTX to configure.
 * @param min_version The minimum protocol version (e.g., TLS1_2_VERSION). Use 0 for default.
 * @param max_version The maximum protocol version (e.g., TLS1_3_VERSION). Use 0 for default.
 * @return true on success, false on failure to set either version if specified.
 */
bool set_tls_protocol_versions(SSL_CTX *ctx, int min_version, int max_version);

/**
 * @brief Configure client certificate authentication (mTLS) for a server SSL_CTX.
 * @ingroup SSL
 * @param ctx The server SSL_CTX to configure.
 * @param client_ca_file_path Path to the PEM-encoded CA certificate file for verifying client certificates.
 *                              If empty, system default CAs might be used, or no specific client CA is set.
 * @param verification_mode The verification mode. The default requires a client certificate: the handshake of a client
 *                          that presents none fails (`VerifyMode::peer_require` on a `Context`). `SSL_VERIFY_PEER` alone
 *                          makes it optional: such a client is served (`VerifyMode::peer`; the default before 3.4, Huly QB-1384).
 * @return true on success, false on failure. The mode is set before the file is loaded, and stays when the file cannot be: a
 *         context used all the same refuses the clients it cannot verify.
 * @note The context's `Context::on_verify` hook is kept, as by `Context::verify()` (3.4, Huly QB-1414). A callback of
 *       `set_custom_verify_callback()` is replaced by OpenSSL's own check: set it after this call.
 */
bool configure_mtls_server_context(SSL_CTX *ctx, const std::filesystem::path &client_ca_file_path,
                                   int verification_mode = SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT);

/**
 * @brief Configure a client SSL_CTX to use a specific client certificate and private key.
 * @ingroup SSL
 * @param ctx The client SSL_CTX to configure.
 * @param client_cert_path Path to the PEM-encoded client certificate chain: the leaf first, then its intermediates.
 * @param client_key_path Path to the PEM-encoded client private key file.
 * @return true on success, false on failure.
 */
bool configure_client_certificate(SSL_CTX *ctx, const std::filesystem::path &client_cert_path, const std::filesystem::path &client_key_path);

/**
 * @brief Set the ALPN protocols for a client SSL_CTX to offer during handshake.
 * @ingroup SSL
 * @param ctx The client SSL_CTX to configure.
 * @param protocols A vector of protocol strings (e.g., {"h2", "http/1.1"}).
 * @return true on success, false on failure.
 */
bool set_alpn_protos_client(SSL_CTX *ctx, const std::vector<std::string> &protocols);

/**
 * @brief Set the ALPN selection callback for a server SSL_CTX.
 * @ingroup SSL
 * @param ctx The server SSL_CTX to configure.
 * @param callback The OpenSSL ALPN selection callback function.
 * @param arg User-defined argument to be passed to the callback.
 * @return true on success (callback was set), false otherwise.
 * @note See OpenSSL documentation for SSL_CTX_set_alpn_select_cb for callback signature and behavior.
 */
bool set_alpn_selection_callback_server(SSL_CTX *ctx, SSL_CTX_alpn_select_cb_func callback, void *arg);

/**
 * @brief Set the ALPN protocols a server SSL_CTX accepts, most preferred first.
 * @ingroup SSL
 * @param ctx The server SSL_CTX to configure.
 * @param protocols The accepted protocols in the server's order of preference (e.g. {"h2", "http/1.1"}); an empty
 *                  name, or one longer than 255 bytes, is skipped.
 * @return true when at least one protocol was installed; false on a null context or nothing to install.
 * @details The list is kept on the context itself, in the state `qb::io::ssl::Context` attaches to it, so it lives
 *          exactly as long as the SSL_CTX: the connections minted from it, and every listener and `Context` sharing
 *          it, read the same list for as long as they hold it. It replaces the list set before on that context --
 *          `Context::alpn` on a server context writes the same one -- and any selection callback installed with
 *          `set_alpn_selection_callback_server`.
 */
bool set_alpn_protos_server(SSL_CTX *ctx, const std::vector<std::string> &protocols);

/**
 * @brief Enable and configure server-side SSL session caching.
 * @ingroup SSL
 * @param ctx The server SSL_CTX to configure.
 * @param cache_size The maximum number of sessions to store in the cache.
 *                   OpenSSL's default is SSL_SESSION_CACHE_MAX_SIZE_DEFAULT.
 *                   A size of 0 means unlimited (not recommended).
 * @return true if session caching was successfully configured, false otherwise.
 * @note This function enables the internal OpenSSL session cache (SSL_SESS_CACHE_SERVER).
 */
bool enable_server_session_caching(SSL_CTX *ctx, long cache_size);

/**
 * @brief Disable client-side SSL session caching for an SSL_CTX.
 * @ingroup SSL
 * @param ctx The client SSL_CTX to configure.
 * @return true if session caching was successfully disabled, false otherwise.
 * @note This prevents SSL objects created from this context from reusing sessions.
 */
bool disable_client_session_cache(SSL_CTX *ctx);

/**
 * @brief Set a custom callback for X.509 certificate verification.
 * @ingroup SSL
 * @param ctx The SSL_CTX to configure.
 * @param callback A user-defined callback function.
 *                 The callback signature is `int callback(int preverify_ok, X509_STORE_CTX *x509_ctx)`.
 *                 It should return 1 for success, 0 for failure.
 * @param verification_mode The verification mode to set (e.g., SSL_VERIFY_PEER).
 *                          This is passed to SSL_CTX_set_verify along with the callback.
 * @return true if the callback and mode were set, false on error (e.g., null context).
 * @note Writes the slot `Context::on_verify` uses. On one context, whichever of the two was set last is the one OpenSSL calls.
 *       A later `configure_mtls_server_context()` or `Context::verify()` replaces it.
 */
bool set_custom_verify_callback(SSL_CTX *ctx, int (*callback)(int, X509_STORE_CTX *), int verification_mode);

/**
 * @brief Set a callback for the client to handle stapled OCSP responses from the server.
 * @ingroup SSL
 * @param ctx The client SSL_CTX to configure.
 * @param callback The callback function of type `int (*cb)(SSL *, void *)`.
 *                 Inside this callback, the user can retrieve the OCSP response using
 *                 `SSL_get_tlsext_status_ocsp_resp()`.
 * @param arg User-defined argument to be passed to the callback.
 * @return true if the callback was set, false otherwise.
 * @note Writes the context's ONE status callback, shared by both roles with `set_ocsp_stapling_responder_server` and `Context::on_ocsp_staple`
 * / `on_ocsp_response`: whichever was set last is the one OpenSSL calls.
 */
bool set_ocsp_stapling_client_callback(SSL_CTX *ctx, int (*callback)(SSL *s, void *arg), void *arg);

/**
 * @brief Set a callback for the server to provide an OCSP response to be stapled.
 * @ingroup SSL
 * @param ctx The server SSL_CTX to configure.
 * @param callback The callback function of type `int (*cb)(SSL *, void *)`.
 *                 This callback is responsible for setting the OCSP response using
 *                 `SSL_set_tlsext_status_ocsp_resp()`.
 * @param arg User-defined argument to be passed to the callback.
 * @return true if the callback was set, false otherwise.
 * @note Writes the context's ONE status callback, shared by both roles with `set_ocsp_stapling_client_callback` and `Context::on_ocsp_staple` /
 * `on_ocsp_response`: whichever was set last is the one OpenSSL calls.
 */
bool set_ocsp_stapling_responder_server(SSL_CTX *ctx, int (*callback)(SSL *s, void *arg), void *arg);

/**
 * @brief Set a callback for server-side SNI (Server Name Indication) handling.
 * @ingroup SSL
 * @param ctx The server SSL_CTX on which to set the callback. This context is used if the callback doesn't switch to another one.
 * @param callback The callback function `int (*cb)(SSL *s, int *al, void *arg)`.
 *                 This callback can inspect the server name and potentially switch to a different SSL_CTX.
 *                 It should return `SSL_TLSEXT_ERR_OK` on success.
 * @param arg User-defined argument to be passed to the callback.
 * @return true if the callback was set, false otherwise.
 * @note Writes the slot `Context::on_sni` uses. On one context, whichever of the two was set last is the one OpenSSL calls.
 */
bool set_sni_hostname_selection_callback_server(SSL_CTX *ctx, int (*callback)(SSL *s, int *al, void *arg), void *arg);

/**
 * @brief Set the SSL/TLS key log callback function.
 * @ingroup SSL
 * @param ctx The SSL_CTX to configure.
 * @param callback The keylog callback function `void (*cb)(const SSL *ssl, const char *line)`.
 *                 This function will be called with lines of text representing key material.
 * @return true if the callback was set, false on error (e.g., null context).
 * @note Writes the slot `Context::on_keylog` uses. On one context, whichever of the two was set last is the one OpenSSL calls.
 */
bool set_keylog_callback(SSL_CTX *ctx, SSL_CTX_keylog_cb_func callback);

/**
 * @brief Configure Diffie-Hellman parameters for a server SSL_CTX.
 * @ingroup SSL
 * @param ctx The server SSL_CTX to configure.
 * @param dh_param_file_path Path to a PEM-encoded DH parameters file.
 * @return true on success, false on failure (e.g., file not found, invalid format).
 * @note Important for PFS with DHE cipher suites (TLS 1.2 and earlier).
 */
bool configure_dh_parameters_server(SSL_CTX *ctx, const std::filesystem::path &dh_param_file_path);

/**
 * @brief Configure preferred ECDH curves for a server SSL_CTX.
 * @ingroup SSL
 * @param ctx The server SSL_CTX to configure.
 * @param curve_names_list A colon-separated list of curve NIDs or names (e.g., "P-256:X25519:P-384").
 *                         If empty, OpenSSL's default list may be used or auto-selection enabled if supported.
 * @return true on success, false on failure to set the curves.
 * @note Important for PFS with ECDHE cipher suites. Using `SSL_CTX_set_ecdh_auto(ctx, 1)` is also an option for some OpenSSL versions.
 */
bool configure_ecdh_curves_server(SSL_CTX *ctx, const std::string &curve_names_list);

/**
 * @struct Session
 * @ingroup SSL
 * @brief Opaque wrapper for an OpenSSL SSL_SESSION object.
 * @details Used for client-side session caching and resumption.
 *          Obtain via socket::get_session() and free via qb::io::ssl::free_session().
 */
struct Session {
    SSL_SESSION *_session_handle = nullptr;
    // Add any other metadata if needed, e.g., creation time, peer identifier

    /** @brief Checks if the session handle is valid (not null). */
    [[nodiscard]] bool
    is_valid() const {
        return _session_handle != nullptr;
    }
};

/**
 * @brief Frees an SSL_SESSION object held by qb::io::ssl::Session.
 * @ingroup SSL
 * @param session The qb::io::ssl::Session object to free. The internal handle will be nullified.
 */
void free_session(Session &session);

/**
 * @brief Enable server-side support for TLS 1.3 Post-Handshake Authentication (PHA).
 * @ingroup SSL
 * @param ctx The server SSL_CTX to configure.
 * @return true if PHA was successfully enabled (or was already enabled), false on error.
 * @note Requires OpenSSL 1.1.1 or later. The server application will also need to handle
 *       the actual authentication request, typically via an info callback or by checking
 *       SSL_get_post_handshake_auth().
 */
bool enable_post_handshake_auth_server(SSL_CTX *ctx);

} // namespace qb::io::ssl
namespace qb::io::transport {
class stcp; // asks what the session holds: `socket::held_()`
}
namespace qb::io::async::detail {
struct ended_by_alert_fn; // asks a socket whose connection ended whether its peer is told why: `socket::ended_by_its_alert_()`
}
namespace qb::io::async::tcp {
template <typename Socket_, typename Func_, typename Negotiator_>
class connector; // hands a failed connect's record over: `socket::carry_failure_()`
} // namespace qb::io::async::tcp
namespace qb::io::tcp::ssl {
class listener; // says of the sockets it hands out that their peer speaks first: `socket::awaits_its_peer_()`

/*!
 * @class socket
 * @ingroup SSL
 * @brief Class implementing secure SSL/TLS TCP socket functionality.
 *
 * This class provides secure socket functionality using OpenSSL for encrypted
 * communications. It inherits from `qb::io::tcp::socket` and adds an SSL/TLS encryption
 * layer to the TCP connection. It handles the SSL handshake process and transparently
 * encrypts/decrypts data for `read` and `write` operations.
 */
class QB_API socket : public tcp::socket {
    std::unique_ptr<SSL, void (*)(SSL *)> _ssl_handle;             /**< Unique pointer managing the OpenSSL `SSL` object. */
    bool                                  _connected;              /**< Flag indicating if the SSL handshake has successfully completed. */
    bool                                  _stream_cut    = false;  /**< `mark_cut()`: this session's stream ends without a `close_notify`. */
    std::uint8_t                          _failure_kind  = 0;      /**< `tls_failure()`'s category, a `failure_kind`: 0, none recorded. */
    int                                   _failure_value = 0;      /**< `tls_failure()`'s value. */
    std::string                           _pending_sni_hostname;   /**< Desired SNI hostname to apply to the next/client SSL handle. */
    std::vector<std::string>              _pending_alpn_protocols; /**< Desired ALPN offers to apply before handshake starts. */
    std::unique_ptr<SSL_SESSION, void (*)(SSL_SESSION *)> _pending_session{
        nullptr, SSL_SESSION_free
    }; /**< Session to resume, held (own ref) until the SSL is minted at connect. */
    bool _pending_disable_resumption = false; /**< Deferred disable_session_resumption(): applied when the SSL is minted at connect. */
    bool _pending_request_ocsp       = false; /**< Deferred request_ocsp_stapling(true): applied when the SSL is minted at connect. */
    /// What the next read writes before it reads anything (`read_wants_write()`), one octet.
    enum class write_first : std::uint8_t {
        no,
        refused,    ///< what the last read, or the last step of the first handshake, could not write
        first_step, ///< no step was made through this socket: OpenSSL says whose is the first, and may hold no descriptor
        not_set_up  ///< the set-up was refused: the session is the next one's, and no step is made of it before (set_up_())
    } _read_wants_write    = write_first::no;
    bool _write_wants_read = false; /**< `write_wants_read()`: the write that answered 0 waits for the peer. */
    bool _handshake_retry  = false; /**< handCheck() kept a socket error: `handshake_wants_write()`. */
    bool _verify_peer = true; /**< Secure-by-default: verify the server certificate chain + hostname on the auto-created client context. Cleared
                                 by set_insecure(). */
    /// `tls_failure_message()`'s detail: the verification's result, an `SSL_get_error()` answer.
    std::int16_t _failure_detail = 0;
    qb::io::ssl::Context
        _ctx; /**< Optional value-semantic context to mint the client SSL from; empty => auto-create a secure client context. */

    /**
     * @brief Performs the SSL handshake check after a non-blocking connect.
     * @return 1 when the handshake is complete, 0 when OpenSSL needs more socket readiness (`SSL_ERROR_WANT_READ` or
     *         `SSL_ERROR_WANT_WRITE`; which one is `handshake_wants_write()`), -1 on any other error (the socket is
     *         disconnected).
     * @private
     */
    int handCheck() noexcept;

    /**
     * @brief Internal method to establish a blocking SSL connection to an address with a specific address family.
     * @param af Address family (AF_INET for IPv4, AF_INET6 for IPv6).
     * @param host Host address string (IP or hostname).
     * @param port Port number to connect to.
     * @return 0 on success (TCP connect and SSL handshake complete), non-zero error code on failure.
     * @private
     */
    int connect_in(int af, std::string const &host, uint16_t port) noexcept;

    int connect_in(int af, std::string const &host, uint16_t port, qb::duration wtimeout) noexcept;

    /**
     * @brief Internal method to initiate a non-blocking SSL connection to an address with a specific address family.
     * @param af Address family (AF_INET for IPv4, AF_INET6 for IPv6).
     * @param host Host address string (IP or hostname).
     * @param port Port number to connect to.
     * @return 0 if TCP connection is in progress or succeeded immediately (SSL handshake may still be pending).
     *         Returns a non-zero error code on immediate TCP connection failure.
     * @private
     */
    int n_connect_in(int af, std::string const &host, uint16_t port) noexcept;

    /**
     * @brief Applies any cached pre-handshake client settings to the current SSL handle.
     * @return true when all requested settings are applied successfully or nothing is pending.
     */
    bool apply_pending_client_settings() noexcept;

    /**
     * @brief Ensure a client `SSL` handle exists, minting it from the bound context or auto-creating one.
     * @return true if `_ssl_handle` is usable, false on allocation failure.
     * @details No-op if a handle already exists (e.g. supplied via `init(SSL*)`). If the socket was built
     *          from an `ssl::Context`, mints `SSL_new(_ctx.native())`; otherwise auto-creates a
     *          secure-by-default client context (TLS 1.2+, system trust store when verifying).
     * @private
     */
    bool ensure_client_ssl_() noexcept;

    /**
     * @brief Apply the per-connection client verification policy to the current SSL handle.
     * @param hostname SNI / hostname-verification target (empty for chain-only, e.g. AF_UNIX).
     * @details Auto-context path: this socket owns the policy (`SSL_VERIFY_PEER` + hostname, or none when
     *          insecure). Context path: honor an explicit `set_insecure()`, else RESPECT the context's own
     *          verify mode and install the per-connection hostname target only when the context already
     *          verifies the peer — never force a mode the user's context did not ask for.
     * @private
     */
    void apply_client_verification_(const std::string &hostname) noexcept;

    /**
     * @brief Set up the client-side TLS state on this socket without connecting TCP.
     * @param hostname Optional SNI hostname.
     * @return 0, or -1 with the marker and the record (`ssl::error::setup_failed`), the socket shut down, as a failed handshake.
     * @details Creates the client `SSL_CTX`/`SSL` (unless one was supplied via init()),
     *          applies SNI/ALPN + peer-verification policy, and calls `SSL_set_connect_state`.
     *          Shared by the blocking `connect()` overloads (via `finish_client_connect_()`),
     *          `n_connect()` (after its TCP connect) and `init_client()` (which runs it on an
     *          already-connected fd for STARTTLS-style opportunistic upgrades). Does NOT touch the fd
     *          until the first `handshake_status()`/`connected()` attaches it to the SSL object.
     * @private
     */
    int setup_client_ssl(std::string const &hostname) noexcept;

    /**
     * @brief Shared completion for the two blocking `connect()` overloads (they differ only in whether the
     *        TCP connect is time-bounded): the connect-error gate, `setup_client_ssl()`, the fd attach and
     *        the inline handshake — identical across both — live here once.
     * @param ret The return value of the underlying `tcp::socket::connect()`.
     * @param err `qb::io::socket::get_last_errno()` captured immediately after that connect.
     * @param hostname SNI / hostname-verification target.
     * @return 0 on success (or connect-in-progress), a non-zero error code / -1 on failure.
     * @private
     */
    int finish_client_connect_(int ret, int err, const std::string &hostname) noexcept;

    /// How `end_session_` records this side's end of the TLS session.
    enum class session_end {
        quiet,  ///< No alert: `quiet_shutdown()`, and an `SSL` object about to be freed.
        notify, ///< The alert, on the socket as it is: `close_notify()`.
        closing ///< The alert, the socket made non-blocking first, or none: `disconnect()`, which closes the connection for good.
    };

    /**
     * @brief End this side of the connection's TLS session, once: the one place a `close_notify` is written.
     * @param how Whether the alert may be sent, and whether the connection is being closed (`session_end`).
     * @return true when the alert was written by this call.
     * @details Nothing while no session is established or a handshake message is in flight (`SSL_in_init`: before
     *          the handshake completed, after a fatal TLS error, during a renegotiation or a post-handshake message
     *          the peer has not finished sending), and nothing once this side's end is recorded. Otherwise OpenSSL
     *          is told the session is over (`SSL_SENT_SHUTDOWN`) -- through `SSL_shutdown()`, called ONCE, when the
     *          alert may be sent, the stream is not marked cut and the `SSL` object writes this socket's descriptor;
     *          set directly when not. A peer whose own `close_notify` was read is answered like any other.
     * @private
     */
    bool end_session_(session_end how) noexcept;

    /// What `tls_failure()` holds: three integers, no string, in the record's own fields.
    enum failure_kind : std::uint8_t { failure_none, failure_system, failure_stream, failure_openssl };

    /**
     * @brief Records what the call that met `SSL_get_error()`'s `answer` ended the stream with (`tls_failure()`): for
     *        `SSL_ERROR_SSL` and `SSL_ERROR_SYSCALL`, the error OpenSSL's SSL library raised for the call, else the
     *        queue's first (emptied before each call), a truncation for "unexpected eof while reading", or, nothing
     *        queued, a system error it saw with none set; for the peer's proper end inside the handshake,
     *        `handshake_not_completed`; for any other answer, `unexpected_result`. Cold: failure paths alone.
     * @private
     */
    void record_failure_(int answer) noexcept;

    /**
     * @brief A handshake that did not complete: what failed it recorded or kept -- the error of the call that failed,
     *        read before the close and set again after it --, the socket disconnected, or shut for sending alone where the
     *        peer has this side's alert to read (`leave_by_alert_()`). Cold.
     * @return -1.
     * @private
     */
    int handshake_failed_(int answer) noexcept;

    /// This side found the error that ended the connection -- a handshake it refuses, a record it cannot take --, and the
    /// alert OpenSSL wrote for it is the last thing the peer has to read. Not an error the peer's own alert told, nor an
    /// end the peer or the network made. One comparison for a connection that recorded no failure.
    [[nodiscard]] bool
    ended_by_its_alert_() const noexcept {
        return _failure_kind == failure_openssl && its_alert_is_the_last_word_();
    }
    [[nodiscard]] bool its_alert_is_the_last_word_() const noexcept;
    friend struct qb::io::async::detail::ended_by_alert_fn;

    /**
     * @brief The end of a connection this side ended by an alert: its sending side shut, what the peer had sent dropped, once
     *        and without waiting (Huly QB-1414, QB-1426). Nothing for another end. Cold.
     * @return Whether it was one.
     * @private
     */
    bool leave_by_alert_() noexcept;

    /// The record of `from`, a socket whose connect failed, taken by the socket a connector hands back (never open).
    void
    carry_failure_(socket const &from) noexcept {
        _failure_kind   = from._failure_kind;
        _failure_value  = from._failure_value;
        _failure_detail = from._failure_detail;
    }
    template <typename Socket_, typename Func_, typename Negotiator_>
    friend class qb::io::async::tcp::connector;

    /// A session whose set-up was not refused. A refused one is kept, with what the program set on it, for the next set-up;
    /// OpenSSL may have left it without its record method, which a step reads.
    [[nodiscard]] bool
    set_up_() const noexcept {
        return _ssl_handle && _read_wants_write != write_first::not_set_up;
    }

    /// The step a handshake under way waits for is to write: a message the socket had no room for, or this side's first,
    /// before which its peer sends nothing. OpenSSL's own state, whoever made the last step -- the program too, on the SSL.
    [[nodiscard]] bool
    handshake_writes_first_() const noexcept {
        const SSL *const ssl = _ssl_handle.get();
        return ssl && SSL_in_init(ssl) == 1
               && (SSL_want_write(ssl) || (_read_wants_write == write_first::first_step && SSL_in_before(ssl) == 1 && SSL_is_server(ssl) == 0));
    }
    /// An accepted session, its descriptor given: the first step is its peer's, and nothing asks OpenSSL whose it is.
    void
    awaits_its_peer_() noexcept {
        _read_wants_write = write_first::no;
    }
    friend class listener;

    /// The decrypted octets the session holds: none before the end of its first handshake.
    [[nodiscard]] std::size_t
    held_() const noexcept {
        const SSL *const ssl = _ssl_handle.get();
        return ssl && (_connected || SSL_in_init(ssl) == 0) ? static_cast<std::size_t>(SSL_pending(ssl)) : 0u;
    }
    friend class qb::io::transport::stcp;

public:
    /** @brief Indicates that this socket implementation is secure */
    constexpr static bool
    is_secure() noexcept {
        return true;
    }
    /**
     * @brief Destructor.
     * @details Frees the `SSL` object if managed, and writes nothing: a socket destroyed while still connected sends
     *          no `close_notify` -- nothing said its stream was whole; `disconnect()` does, and the destructor of a
     *          TLS stream calls it, after `quiet_shutdown()` when it drops output still queued. OpenSSL is told the
     *          session is over all the same, so a session saved with `get_session()` still resumes (Huly QB-1270).
     *          The base class destructor handles closing the underlying TCP socket.
     */
    ~socket() noexcept;

    /**
     * @brief Default constructor. Creates an uninitialized SSL socket.
     *        Call `init()` with an `SSL_CTX` and then a `connect` or `accept` related method.
     */
    socket() noexcept;

    /**
     * @brief Construct a client socket bound to a value-semantic `qb::io::ssl::Context`.
     * @param ctx The TLS context the connection's `SSL` is minted from — e.g.
     *            `qb::io::ssl::Context::client().alpn({"h2"})`. Shared by reference count, so there is no
     *            manual `SSL_CTX` lifetime management. Per-connection settings (`sni()`, `resume()`,
     *            `insecure()`) still apply on top of it.
     */
    explicit socket(qb::io::ssl::Context ctx) noexcept;

    /**
     * @brief Constructor from an existing OpenSSL `SSL` structure and an established `tcp::socket`.
     * @param ssl_ptr Pointer to an initialized `SSL` object (e.g., from `SSL_new` with an `SSL_CTX`).
     *                This `ssl::socket` will take ownership if `ssl_ptr` is not null.
     * @param sock A `tcp::socket` that is already connected (for clients) or accepted (for servers).
     *             The file descriptor from `sock` will be associated with the `SSL` object.
     *             The state of `sock` is moved into this `ssl::socket`.
     */
    socket(SSL *ssl_ptr, tcp::socket &sock) noexcept;

    /**
     * @brief Deleted copy constructor. SSL sockets are not copyable.
     */
    socket(socket const &rhs) = delete;

    /**
     * @brief Move constructor: what `rhs` holds travels, its failure (`tls_failure()`) too; `rhs` is left answering none.
     */
    socket(socket &&rhs);

    /**
     * @brief Move assignment: @p rhs holds this socket's former descriptor afterwards (a swap), and no failure record.
     * @return Reference to this socket.
     * @details Releases this socket's current `SSL` before taking over @p rhs. Under the
     *          reference-counted `SSL_CTX` model (`SSL_free` drops the `SSL`'s own context reference;
     *          the socket never `SSL_CTX_free`s directly), a defaulted memberwise move would already
     *          be correct — the explicit release simply keeps the teardown ordering obvious for an
     *          in-place reconnect. A caller that passes its own context via `init()` owns that
     *          `SSL_CTX` and must free it (see `create_client_context()`).
     */
    socket &operator=(socket &&rhs) noexcept;

    /**
     * @brief Initialize the SSL socket with an OpenSSL `SSL` handle.
     * @param handle A pointer to an `SSL` object, typically created using `SSL_new()` from an `SSL_CTX`.
     *               This `ssl::socket` takes ownership of the handle via `std::unique_ptr`.
     *               The underlying TCP socket must be set separately (e.g. via move construction or assignment from `tcp::socket`).
     * @note The `SSL` object should not yet have a file descriptor associated if this socket is to be used for a new connection.
     */
    void init(SSL *handle = nullptr) noexcept;

    /**
     * @brief Establish a blocking SSL/TLS connection to a remote endpoint.
     * @param ep The `qb::io::endpoint` of the remote server.
     * @param hostname Hostname (or IP literal) used for BOTH Server Name Indication **and the
     *                 certificate verification target**. See the warning below before omitting it.
     * @return 0 on successful connection and SSL handshake, non-zero error code on failure.
     * @details Requires `init(SSL_CTX*)` to have been called first to set up the SSL context for this socket.
     * @warning Leaving @p hostname empty does **not** merely skip SNI. It also leaves the connection
     *          with *chain verification only*: the peer's certificate must chain to a trusted CA, but
     *          nothing checks that it was issued for the host you meant to reach, so any valid
     *          certificate from any trusted CA is accepted. Prefer `connect(uri)` / `n_connect(uri)`,
     *          which take the hostname from the URI, or pass it explicitly here. The empty default
     *          exists for transports that genuinely have no hostname (Unix domain sockets), where
     *          only the chain is meaningful. To turn verification off deliberately, call
     *          `set_insecure()` — that choice should be explicit, never a side effect of an omitted
     *          argument.
     */
    int connect(endpoint const &ep, std::string const &hostname = "") noexcept;

    /**
     * @brief Like `connect(endpoint, hostname)` but bounds the underlying TCP connect phase.
     */
    int connect(endpoint const &ep, std::string const &hostname, qb::duration wtimeout) noexcept;

    /**
     * @brief Establish a blocking SSL/TLS connection to a remote endpoint specified by a URI.
     * @param u The `qb::io::uri` of the remote server. The URI's host is used for SNI if not overridden.
     * @return 0 on success, non-zero error code on failure.
     */
    /**
     * @brief Connect over TLS to the first of `endpoints` whose TCP connect succeeds (since 3.3).
     * @param endpoints Addresses to try, in order.
     * @param hostname Name for SNI and certificate verification.
     * @return 0 once the TLS handshake on the answering address succeeded; non-zero otherwise.
     * @details The TCP fallback of `tcp::socket::connect(endpoints)` (an open socket gets the first address
     *          only), then the client TLS state and the handshake once, on the address that answered. A TLS
     *          failure does not move to the next address: it would present the same server.
     */
    int connect(std::vector<qb::io::endpoint> const &endpoints, std::string const &hostname) noexcept;

    /** @brief `connect(endpoints, hostname)` with the TCP part bounded by `wtimeout`, shared between attempts. */
    int connect(std::vector<qb::io::endpoint> const &endpoints, std::string const &hostname, qb::duration wtimeout) noexcept;

    int connect(uri const &u) noexcept;

    /**
     * @brief URI connect with a bounded TCP connect (TLS handshake is not separately timed here).
     */
    int connect(uri const &u, qb::duration wtimeout) noexcept;

    /**
     * @brief Establish a blocking SSL/TLS connection to an IPv4 server.
     * @param host The hostname or IP address string of the server. Used for SNI.
     * @param port The port number of the server.
     * @return 0 on success, non-zero error code on failure.
     */
    int connect_v4(std::string const &host, uint16_t port) noexcept;

    /**
     * @brief Establish a blocking SSL/TLS connection to an IPv6 server.
     * @param host The hostname or IP address string of the server. Used for SNI.
     * @param port The port number of the server.
     * @return 0 on success, non-zero error code on failure.
     */
    int connect_v6(std::string const &host, uint16_t port) noexcept;

    /**
     * @brief Establish a blocking SSL/TLS connection over a Unix domain socket (conceptual, as SSL is typically over TCP).
     * @param path The file system path of the Unix domain socket.
     * @return 0 on success, non-zero error code on failure.
     * @note SSL over Unix domain sockets is uncommon but technically possible if the peer expects it.
     */
    int connect_un(std::filesystem::path const &path) noexcept;

    /**
     * @brief Initiate a non-blocking SSL/TLS connection to a remote endpoint.
     * @param ep The `qb::io::endpoint` of the remote server.
     * @param hostname Hostname (or IP literal) used for BOTH Server Name Indication **and the
     *                 certificate verification target**. See the warning below before omitting it.
     * @return 0 if the TCP connect completed at once; -1 if it is pending, with `get_last_errno()` reporting
     *         in-progress (preserved across the SSL setup), or on failure, with the connect's own error.
     * @details Sets up SNI and the verification target if `hostname` is provided. After this call, use
     *          event loop mechanisms to wait for socket writability, then call `connected()` to
     *          perform/complete the SSL handshake.
     * @warning Same hazard as the blocking `connect(endpoint, hostname)`: an empty @p hostname leaves
     *          the handshake with *chain verification only*, so a valid certificate issued for a
     *          different host is accepted. The framework's own async path is unaffected —
     *          `async::tcp::connector` connects through `n_connect(uri)`, which supplies the URI host —
     *          but a direct caller of this overload must pass the hostname, or call `set_insecure()`
     *          to make the choice explicit.
     */
    int n_connect(qb::io::endpoint const &ep, std::string const &hostname = "") noexcept;

    /**
     * @brief Finalizes a non-blocking SSL connection after the underlying TCP socket is connected.
     * @return 0 if SSL handshake completed successfully or is in progress without error (`SSL_ERROR_WANT_READ/WRITE`).
     *         A non-zero SSL error code or negative value on handshake failure.
     * @details This method performs the SSL handshake (`SSL_connect` or `SSL_accept`).
     *          It should be called when a non-blocking `connect` (or `accept` on server side)
     *          has established the TCP layer, and the socket is ready for the SSL handshake I/O.
     *          Sets the internal `_connected` flag on successful handshake.
     */
    int connected() noexcept;

    /**
     * @brief Prepare a client TLS handshake on an ALREADY-CONNECTED socket (no TCP connect).
     * @param hostname Optional SNI hostname (also used for hostname verification when verifying).
     * @return 0 on success, non-zero on failure.
     * @details This is the entry point for opportunistic / STARTTLS-style TLS upgrades: take a
     *          plaintext `tcp::socket` that has already been connected (and used for a plaintext
     *          negotiation, e.g. PostgreSQL's SSLRequest, SMTP/IMAP `STARTTLS`), move it into an
     *          `ssl::socket`, call `init_client()`, then drive `handshake_status()` from the event
     *          loop until it returns 1. Pair with `qb::io::async::tcp::starttls_connect()`. Honors the
     *          secure-by-default verification policy unless `set_insecure()` was called first.
     */
    int init_client(std::string const &hostname = "") noexcept;

    /**
     * @brief Progress the TLS handshake and report its precise state.
     * @return 1 when the TLS handshake is complete, 0 when OpenSSL needs more
     *         socket readiness (WANT_READ/WANT_WRITE, or since 3.4 a socket error it keeps the
     *         handshake after: `handshake_wants_write()`), -1 on fatal error.
     * @details A failure shuts the socket down, `tls_failure()` says why, and the descriptor stays this socket's. A side
     *          that refused its peer shuts its sending side alone and drops what the peer had sent, once and without
     *          waiting, so that the peer can read the alert that says why (3.4, Huly QB-1414, QB-1426). The loop of an io
     *          object, or of a connector, then closes it after the peer; a program that drives the socket itself closes
     *          it, and what the peer sends between the two resets the connection. `read()` and `write()` do the same where
     *          they meet a TLS error of their own after the handshake.
     */
    int handshake_status() noexcept;

    /**
     * @brief The direction a pending handshake waits on: true when OpenSSL's last step blocked on WRITING (its
     *        output did not fit the socket), false when it waits for the peer's bytes -- or there is no handle.
     * @details Meaningful after `handshake_status()` returned 0, which is when an event loop re-arms the descriptor:
     *          watch `EV_WRITE` for true and `EV_READ` for false, never both -- a connected socket is always
     *          writable, so a write watch on a handshake that waits to read wakes the loop on every pass until the
     *          peer answers (Huly QB-301). It reads the state OpenSSL keeps (`SSL_want_write`); no I/O. True as well
     *          after a step met a socket error a call is made again after (`ENOBUFS`, an `EINTR` from a BIO that fails
     *          a call with it) and OpenSSL kept the handshake: `handshake_status()` answered 0, not -1, and the step is
     *          made again when the socket can take a write -- until 3.4 such an error ended the connection (Huly
     *          QB-1270). An error that persists is met again on every such pass, as a write is made again after it:
     *          the async connectors stop at their deadline, and one given no timeout does not stop. A blocking
     *          `connect()` has no pass to make it again: such an error fails it, as before.
     */
    [[nodiscard]] bool handshake_wants_write() const noexcept;

    /**
     * @brief Whether the TLS handshake of the connection this socket holds has completed: false once the connection is
     *        ended -- `close()`, `disconnect()` --, the socket moved from or set up for another connection, until that
     *        connection's own handshake completes (Huly QB-1284).
     */
    [[nodiscard]] bool handshake_complete() const noexcept;

    /**
     * @brief Whether the next `read()` must WRITE before it can read: the one that just answered -1 with a would-block,
     *        made again when the socket can take a write, not when it is readable (Huly QB-1270), and the first one of a
     *        connection this side opens, which sends the ClientHello (Huly QB-1284).
     * @details A read writes when a handshake message answers what it read -- a TLS 1.2 client's ClientHello answering
     *          its server's HelloRequest, a server's answer to a renegotiation its context allows the client, a TLS 1.3
     *          client's Certificate and Finished answering a post-handshake CertificateRequest, a server's own
     *          handshake flight --, and the socket may not take it now: OpenSSL then reports `SSL_ERROR_WANT_WRITE`, or
     *          a socket error that write met and it lets the session go on after (`ENOBUFS`, an `EINTR` from a BIO that
     *          fails a write with it; it does not say whether such an error met the read's own write or its receive,
     *          and a read made again on a writable socket is made at once). The peer usually waits for that message
     *          before it sends anything more: a read made again on readability alone waits for ever. Set by the
     *          `read()` that answered -1 so, as `handshake_wants_write()` is by a `handshake_status()` that answered 0,
     *          and lowered by the next `read()`, whatever that one answers -- data included (3.4): the io objects read
     *          it after the -1, watch writability too, and read again when it comes; a component whose reading is
     *          suspended asks it later, to tell that wait from its suspension. While a handshake is under way it
     *          speaks of the step to make, whichever call makes it: true from a connect until this side's ClientHello,
     *          false on a server's side, whose peer speaks first, then true after a step the socket refused, one the
     *          program made on the `SSL` object itself included. An io object started there, or whose reading is resumed,
     *          makes its next read when the socket can take a write. After a `read()` that answered -1, and after a
     *          step of the handshake the socket refused this object, it is this object's own mark, kept until the next
     *          step or `read()` made through it; without that mark it reads OpenSSL's state (`SSL_in_init()`,
     *          `SSL_want_write()`), with no I/O. A program that then makes the refused step on the `SSL` object itself
     *          leaves the mark: one wake too many, never one too few. A TLS 1.3 KeyUpdate the peer requests is
     *          answered by this side's next `write()`, never by a read (OpenSSL's choice; measured).
     */
    [[nodiscard]] bool
    read_wants_write() const noexcept {
        return _read_wants_write == write_first::refused || handshake_writes_first_();
    }

    /**
     * @brief Whether the `write()` that just answered 0 waits for the PEER: OpenSSL must read a handshake message
     *        before it writes anything (`SSL_ERROR_WANT_READ` -- a renegotiation, a handshake still in progress), and
     *        a write made again when the socket is writable takes nothing (Huly QB-1270).
     * @details False when it waits for room in the socket (`SSL_ERROR_WANT_WRITE`). Meaningful right after `write()`
     *          answered 0: the io objects read it there and stop watching writability -- a connected socket stays
     *          writable, and the loop was woken on every pass until the peer answered --; the read that takes the
     *          peer's message makes the write again.
     */
    [[nodiscard]] bool
    write_wants_read() const noexcept {
        return _write_wants_read;
    }

    /**
     * @brief Whether a handshake is under way on this connection after its first one completed -- a TLS 1.2
     *        renegotiation, a TLS 1.3 post-handshake message being taken or answered (Huly QB-1270).
     * @details OpenSSL takes the peer's application data during such a handshake from `SSL_read()` alone: an
     *          `SSL_write()` made then drives the handshake too, and the connection ends when the peer's next record is
     *          application data -- a TLS 1.2 server may send it behind its HelloRequest (measured with OpenSSL 3.5).
     *          `io<>` and the server sessions let their read drive such a handshake and write what is queued once it
     *          completes -- not while `close_after_deliver()` drains, their read pass off, nor `output<>`, which never
     *          reads: their write still drives it --; a hand-driven socket that reads does the same. OpenSSL's
     *          `SSL_in_init()` once connected: no I/O.
     */
    [[nodiscard]] bool
    rehandshaking() const noexcept {
        return _connected && _ssl_handle && SSL_in_init(_ssl_handle.get()) == 1;
    }

    /**
     * @brief Whether a handshake is under way on this connection: the first one, or a later one (`rehandshaking()`).
     * @details What a component whose reading is suspended asks (`io<>::pause_reading()`, Huly QB-1270): OpenSSL
     *          completes a handshake from reads, so the reads it needs go on through a suspension. OpenSSL's
     *          `SSL_in_init()`: no I/O.
     */
    [[nodiscard]] bool
    handshaking() const noexcept {
        return _ssl_handle && SSL_in_init(_ssl_handle.get()) == 1;
    }

    /**
     * @brief Initiate a non-blocking SSL/TLS connection to a remote URI.
     * @param u The `qb::io::uri` of the remote server. Host from URI is used for SNI.
     * @return 0 on TCP connection progress/success, non-zero error on immediate failure.
     */
    int n_connect(uri const &u) noexcept;

    /**
     * @brief Initiate a non-blocking SSL/TLS connection to an IPv4 server.
     * @param host Hostname or IP string for connection and SNI.
     * @param port Server port number.
     * @return 0 on TCP connection progress/success, non-zero error on immediate failure.
     */
    int n_connect_v4(std::string const &host, uint16_t port) noexcept;

    /**
     * @brief Initiate a non-blocking SSL/TLS connection to an IPv6 server.
     * @param host Hostname or IP string for connection and SNI.
     * @param port Server port number.
     * @return 0 on TCP connection progress/success, non-zero error on immediate failure.
     */
    int n_connect_v6(std::string const &host, uint16_t port) noexcept;

    /**
     * @brief Initiate a non-blocking SSL/TLS connection over a Unix domain socket.
     * @param path Path to the Unix domain socket.
     * @return 0 on TCP connection progress/success, non-zero error on immediate failure.
     */
    int n_connect_un(std::filesystem::path const &path) noexcept;

    /**
     * @brief Close the SSL/TLS connection and the underlying socket.
     * @return 0 on success, non-zero error code from the base-class `disconnect()`.
     * @details Ends the TLS stream first -- as `close_notify()` does: one alert, never awaited, the answer to the
     *          peer's own when it ended the session first, none when the socket cannot take it -- then shuts the TCP
     *          connection down in both directions, so the peer reads everything written, the alert, then EOF. Until
     *          3.4 no alert was sent and an OpenSSL 3 peer read every connection qb ended as cut short
     *          (`SSL_R_UNEXPECTED_EOF_WHILE_READING`, Huly QB-1270). It never blocks: a socket still in blocking
     *          mode is made non-blocking for the alert and left so -- the connection is over --, and the alert is not
     *          written where the system refuses to make it so (Huly QB-1414). `stream::close()` and the destructor
     *          of every TLS stream call it, after `quiet_shutdown()` when they drop output still queued; call
     *          `quiet_shutdown()` first yourself to close without the alert. On macOS the FIN leaves
     *          after the peer's own too: XNU refuses a shutdown of both directions once its receiving side is shut,
     *          and `qb::io::socket::shutdown()` then shuts the sending side alone (3.4, Huly QB-1270).
     *          With input left unread this TCP shutdown is a reset on Windows, which destroys what the peer has
     *          received and not read yet, the alert included: the async objects hand their descriptor to the loop
     *          instead. The `SSL` object -- and, through it, its reference to the reference-counted `SSL_CTX` -- is
     *          released when the socket is destroyed or re-`init()`ed, not here.
     */
    int disconnect() noexcept;

    /**
     * @brief `tcp::socket::close()`, the `SSL` object taken off the descriptor first (since 3.4, Huly QB-1424).
     * @param shut_how What the `shutdown()` made before the close ends, `QB_SD_NONE` for none.
     * @details The number of a closed descriptor may be another connection's at once: a `read()` or a `write()` made after
     *          this one reaches no descriptor and fails (`EBADF`, `WSAENOTSOCK`), whatever the system did with the number.
     *          What the session knows is still answered, and a BIO of the program's own that does not speak through this
     *          descriptor -- a pair in memory -- is left as it is. Sends no `close_notify`: `disconnect()` does.
     */
    void close(int shut_how = QB_SD_BOTH) noexcept;

    /**
     * @brief Tell the peer this side sends nothing more: one TLS `close_notify` alert, never awaited.
     * @return true when the alert was handed to the socket by this call: the peer will read a clean end of stream.
     * @details The fast shutdown OpenSSL documents (`SSL_shutdown()` called once): this side's alert is written and
     *          the peer's is not waited for, so the caller half-closes or closes right after. What the peer still
     *          sends can be read until then; nothing more can be written: `write()` fails, and a would-block an
     *          earlier call left as the last socket error is replaced by the error of a write after a shutdown, so
     *          that the failure never reads as "try again". One call, nothing retried: a non-blocking socket that
     *          cannot take the alert now (`SSL_ERROR_WANT_WRITE`) is not waited for -- false. Its blocking mode is left as
     *          it is: on a blocking socket the alert is a write like any other, and waits for room as `write()` does
     *          (`disconnect()` is the call that never blocks).
     *
     *          No alert is sent, and false returned:
     *          - while no session is established or a handshake message is in flight -- before the handshake
     *            completed, after a fatal TLS error (OpenSSL forbids the call, and has sent the alert the error called
     *            for; OpenSSL 4 makes one of a socket error met by a receive or by a write of application data, a reset
     *            and the errors qb-io makes a call again after included), during a renegotiation, or while a TLS 1.3
     *            post-handshake message is still arriving: nothing is recorded either;
     *          - once this side's end is recorded: a second call, after `quiet_shutdown()`, or after `read()` or
     *            `write()` met a socket error -- a reset (`SSL_ERROR_SYSCALL`: OpenSSL forbids the call from there);
     *          - on a stream marked cut (`mark_cut()`);
     *          - when OpenSSL still holds a record it could not write whole: the alert may not overtake it;
     *          - on an `SSL` object in OpenSSL's own quiet-shutdown mode (`SSL_set_quiet_shutdown`,
     *            `SSL_CTX_set_quiet_shutdown`), which qb set on every client until 3.4 and no longer sets, or one
     *            that does not write this socket's descriptor.
     *
     *          A peer that ended the session itself -- its `close_notify` was read -- IS answered, since 3.4: each
     *          side sends its alert before it closes its sending direction (RFC 8446 6.1), and a peer that waits
     *          for this side's reads a clean end where it read an unexpected EOF. Its bare EOF and a fatal alert
     *          are the first case, OpenSSL's own state the judge; a reset this socket read is the second with
     *          OpenSSL 3 and the first with OpenSSL 4.
     *
     *          In every case but the first OpenSSL is told this side's end of the session (`SSL_SENT_SHUTDOWN`): an
     *          `SSL` object freed without it has its session discarded, and a session saved with `get_session()`
     *          would no longer resume. Nothing is left in the thread's OpenSSL error queue. A reset that `read()` or
     *          `write()` has met recorded this side's end then (the second case; with OpenSSL 4, which ended the
     *          session there itself, the first, and the session still resumes); one not met yet leaves the session
     *          as it was: the alert is attempted, and the socket refuses the write. qb-io calls this when the io
     *          object that owns the socket ends a connection whose output it has written
     *          (`async::detail::end_transport`, and the lingering close of `close_after_deliver()`); call it yourself
     *          only to half-close a socket you drive directly.
     */
    bool close_notify() noexcept;

    /**
     * @brief End this side of the TLS session without a word: no `close_notify`, now or from a later `disconnect()`.
     * @details For a stream that is CUT rather than ended -- output queued above this socket is being dropped, so an
     *          alert would tell the peer that a truncated message is whole.
     *          OpenSSL is told the session is over (`SSL_SENT_SHUTDOWN`), so a saved session still resumes; nothing
     *          is written. A no-op while no session is established (`close_notify()`'s first case) and once this
     *          side's end is recorded. Not OpenSSL's quiet-shutdown MODE, which this resembles: no mode is set, and
     *          only this side's end is recorded. qb-io calls it for a connection, or a stream closed or destroyed,
     *          that ends with output still queued, whoever ended it. It knows what it has queued, not what the
     *          application still meant to send: an application that abandons a message half-way -- a body the end of
     *          the connection delimits -- calls `transport().quiet_shutdown()` before its `disconnect()`.
     */
    void quiet_shutdown() noexcept;

    /**
     * @brief Mark this session's TLS stream as CUT: it goes on, and whoever ends it sends no `close_notify`.
     * @details For a transport that leaves its owner while output that owner still had queued is dropped
     *          (`io_handler::extractSession()` calls it): the octets are missing from the middle of the stream, so
     *          its end must not say it is whole, whatever the next owner writes. Unlike `quiet_shutdown()` the
     *          session is not ended -- reads and writes go on -- and the mark travels with the socket when it is
     *          moved. It ends with the session: a new connection, or another `SSL` handle, starts without it.
     */
    void mark_cut() noexcept;

    /**
     * @brief Give the descriptor away: the caller, or what it hands it to, closes it.
     * @return The descriptor; this socket holds none afterwards.
     * @details The `SSL` object is detached from the descriptor first -- its socket BIO is freed (`BIO_NOCLOSE`: the
     *          descriptor stays open) -- and the connected state cleared. The inherited `tcp::socket::release_handle()`
     *          would leave a healthy `SSL` object bound to a number this socket no longer owns: once that number is
     *          closed and handed out again, a `write()` on this socket completes the "handshake" it already had and
     *          writes a TLS record of the ended connection into an unrelated one (Huly QB-1270). A `read()` or
     *          `write()` after this fails; the `SSL` object itself is released by the destructor or the next
     *          `init()`, as after `disconnect()`. Nothing is written here, nor by a `disconnect()` after it: call
     *          `close_notify()` first to end the TLS stream. qb-io calls it when the io object that owns this
     *          socket ends its own connection (`async::detail::end_transport`), after the `close_notify` of a
     *          connection whose output was written: the thread's loop then closes the descriptor after the peer,
     *          reading the socket raw -- what the peer answers, its own `close_notify` included, is dropped as
     *          bytes. Kernel TLS is not enabled by qb; on a descriptor that carries it the kernel, not the `SSL`
     *          object, holds the record keys and that raw read would return what the kernel decides -- see
     *          `readme/3_qb_io/transports.md`.
     */
    socket_type release_handle() noexcept;

    /**
     * @brief Read decrypted data from the secure SSL/TLS socket.
     * @param data Pointer to the buffer where decrypted data will be stored.
     * @param size Maximum number of bytes to read into the buffer.
     * @return Number of bytes actually read and decrypted; 0 when nothing can be read yet (`SSL_ERROR_WANT_READ`, a
     *         handshake still in progress that waits for the peer); -1 with a would-block (`EWOULDBLOCK`) when the read
     *         must WRITE first and the socket cannot take that write now -- `read_wants_write()` is then true: read
     *         again when the socket can take a write (Huly QB-1270); -1 on the peer's `close_notify` and on an error --
     *         never with a would-block an earlier call left (OpenSSL refused the read: `ECONNABORTED` then).
     * @details Internally calls `SSL_read()`. A socket error the io layer does not try again after (a reset:
     *          `SSL_ERROR_SYSCALL`, after which OpenSSL forbids `SSL_shutdown()`) records this side's end of the
     *          session without the alert, as `quiet_shutdown()` does: nothing more is written into that connection
     *          (Huly QB-1270) -- with OpenSSL 4 nothing needs recording, OpenSSL ended the session itself. One it tries
     *          again after (`ENOBUFS`, an `EINTR` from a BIO that fails a call with it), where OpenSSL lets the session
     *          go on (OpenSSL 3 does, and OpenSSL 4 when the error met a handshake message's write, a renegotiation's
     *          ClientHello), is reported as the read that must write first: OpenSSL does not say whether it met the
     *          read's own handshake write or its receive, and a read made again on a writable socket is made at once
     *          -- before 3.4 an `ENOBUFS` there ended the connection, and the other errors waited for readability.
     *          Where OpenSSL ended the session -- OpenSSL 4 does when the error met the receive, renegotiating or not --
     *          the read reports it aborted instead: `ECONNABORTED` (`WSAECONNABORTED` on Windows), an error nobody
     *          reads again after (measured: 4.1.0).
     */
    int read(void *data, std::size_t size) noexcept;

    /**
     * @brief Write data to be encrypted and sent over the SSL/TLS socket.
     * @param data Pointer to the plaintext data to be encrypted and sent.
     * @param size Number of bytes to send from the `data` buffer.
     * @return Number of bytes successfully encrypted and written to the SSL/TLS layer.
     *         This can be less than `size` if the SSL/TLS layer cannot accept all data immediately; 0 when it takes
     *         nothing now -- `write_wants_read()` says whether it waits for the peer's next message or for room in the
     *         socket (Huly QB-1270).
     *         Returns a negative value on error.
     * @details Internally calls `SSL_write()`. A socket error the io layer does not write again after (a reset:
     *          `SSL_ERROR_SYSCALL`) records this side's end of the session without the alert, as after `read()`'s.
     *          One it writes again after (`ENOBUFS`, which OpenSSL's socket BIO reports as a failure) is left to the
     *          caller, where OpenSSL lets the session go on: OpenSSL 3 does (in a TLS 1.2 renegotiation it ends it at
     *          the write made again), and OpenSSL 4 where the write sends a KeyUpdate answer first; where OpenSSL ended
     *          it -- OpenSSL 4 on a write of application data -- the write reports it `ECONNABORTED`
     *          (`WSAECONNABORTED`) at once, as `read()` does (measured: OpenSSL 4.1.0).
     */
    int write(const void *data, std::size_t size) noexcept;

    /**
     * @brief Get the underlying OpenSSL `SSL` handle.
     * @return Pointer to the `SSL` object, or `nullptr` if not initialized.
     * @note Allows direct access to the OpenSSL API for advanced configuration or inspection if needed. A socket that
     *       connects again keeps the object, except after a connection that left a renegotiation unfinished: OpenSSL
     *       refuses that object another handshake, and the connect takes a copy of it, settings included (3.4, Huly
     *       QB-1270). Ask again after a connect. The copy does not have what OpenSSL cannot read back from an object the
     *       program configured itself: its groups, an ALPN list (`set_alpn_protocols()`'s is kept), a maximum fragment
     *       length, the callbacks of a pre-shared key. Set those on the `ssl::Context`, whose every session has them.
     *       Certificate Transparency asked for on the object alone is kept (OpenSSL 4.1), or that connect refused.
     */
    [[nodiscard]] SSL *ssl_handle() const noexcept;

    /**
     * @brief Compute the RFC 5929 `tls-server-end-point` channel-binding value.
     * @return The hash of the peer's (server's) certificate; empty with no SSL handle, with no peer certificate, and when its
     *         signature has no digest of its own, is of an algorithm OpenSSL does not know, or names a digest this OpenSSL
     *         cannot compute -- the peer chooses its certificate: a caller that must bind refuses (Huly QB-1283).
     * @details The hash algorithm is the digest of the certificate's signature as OpenSSL reads it (`X509_get_signature_info`:
     *          for RSA-PSS the digest its parameters name), MD5 and SHA-1 upgraded to SHA-256 per RFC 5929 §4.1. A signature
     *          with no digest of its own -- Ed25519 is the common case; Ed448, RSA-PSS without parameters and others end the
     *          same way -- has no binding by the RFC, and PostgreSQL and libpq refuse it: no hash, never one no peer shares.
     * @throws std::bad_alloc when there is no memory for the hash, as each of the six calls below that hands back what
     *         OpenSSL holds: never an empty answer, which would say that there is nothing to hand back (Huly QB-1284).
     */
    std::vector<unsigned char> tls_server_end_point() const;

    /**
     * @brief Get details of the peer's certificate, if available.
     * @return A qb::io::ssl::Certificate structure. Empty if no certificate or handshake not complete.
     */
    qb::io::ssl::Certificate get_peer_certificate_details() const;

    /**
     * @brief Get the negotiated cipher suite string.
     * @return A string describing the cipher suite, or empty if not connected/negotiated.
     */
    std::string get_negotiated_cipher_suite() const;

    /**
     * @brief Get the negotiated TLS protocol version string.
     * @return A string like "TLSv1.2", "TLSv1.3", or empty if not connected/negotiated.
     */
    std::string get_negotiated_tls_version() const;

    /**
     * @brief Get the ALPN protocol selected by the peer (typically for clients) or by this endpoint (for servers).
     * @return The selected protocol string (e.g., "h2", "http/1.1"), or empty if ALPN was not used or no protocol was selected.
     */
    std::string get_alpn_selected_protocol() const;

    /**
     * @brief Get the last OpenSSL error string for the current SSL handle.
     * @return OpenSSL's text for the reason a refused set-up recorded, which its queue does not keep (Huly QB-1395); else
     *         for the newest entry of the thread's OpenSSL error queue, "No SSL error in queue" when it holds none;
     *         "No SSL handle" on a socket that has none.
     */
    std::string get_last_ssl_error_string() const;

    /**
     * @brief What ended this connection's TLS stream, when TLS did (Huly QB-1284): a handshake
     *        that did not complete -- a certificate refused, an alert, the peer's end before it completed --, a TLS error
     *        after it, the stream cut without the peer's `close_notify` (`qb::io::ssl::error::stream_truncated`), or a
     *        call OpenSSL suspended for a callback qb does not resume. Empty for a clean end and for a socket error,
     *        which the socket's own error tells.
     * @details Recorded by the first call that met it -- `read()`, `write()`, a handshake step; one made again keeps it --,
     *          which leaves the thread's last socket error at `qb::io::ssl::failure_marker`, never 0 nor a would-block: an io object tells
     *          it in `event::disconnected` where it tells a call's own error, and the async connector hands it over in
     *          the never-open socket of a failed connect. The value is OpenSSL's packed error code in
     *          `qb::io::ssl::openssl_category()`, a `qb::io::ssl::error`, or a system error OpenSSL queued with none set.
     *          OpenSSL's code is the SSL library's reason for the failed call: the first entry of OpenSSL's queue that
     *          is the SSL library's -- not an entry another library queued before it (a store's, a provider's, the
     *          system's, an application callback's), nor the wrapper OpenSSL 3.2 and later raise after it ("record
     *          layer failure") --; the queue's first when the SSL library raised none; past the 15 entries OpenSSL
     *          keeps, the first SSL-library entry of those left. OpenSSL's queue is left as the call left it, entry by
     *          entry -- an application reads back what its callback raised --, but for its marks, and for a datum that
     *          is no string (no `ERR_TXT_STRING`), put back without it. A set-up refused before any handshake is told by
     *          the same rule over what the refused call queued, whatever the program had left there, and leaves none of
     *          it (Huly QB-1395); `qb::io::ssl::error::setup_failed` when it queued nothing. Kept after `close()`,
     *          carried by a move (the moved-from socket answers none); cleared where a connect begins, STARTTLS's in the
     *          async connector.
     */
    [[nodiscard]] std::error_code tls_failure() const noexcept;

    /// OpenSSL's reason for `tls_failure()` ("certificate verify failed: self-signed certificate") -- "qb.ssl error <code>"
    /// after OpenSSL 3's own teardown --, or qb's words for a `qb::io::ssl::error`; empty when none, and when it cannot be
    /// built (an allocation that fails). Built when asked from the record: the socket keeps no string.
    [[nodiscard]] std::string tls_failure_message() const noexcept;

    /**
     * @brief Disable SSL/TLS session resumption for this specific connection (client-side).
     * @details Call before the SSL handshake. Sets SSL_OP_NO_TICKET and
     *          SSL_OP_NO_SESSION_RESUMPTION_ON_RENEGOTIATION and clears any set session
     *          (`SSL_set_session(ssl, NULL)`). If the `SSL` handle is not minted yet (a socket built from an
     *          `ssl::Context`), the request is DEFERRED and applied when the handle is created at connect;
     *          any pending `resume()` session is dropped, since disabling resumption and resuming are
     *          mutually exclusive (the last of the two calls wins).
     * @return Always true — the request is applied to the existing handle or deferred to connect.
     * @warning "Call before the SSL handshake" is a REQUIREMENT, not a style preference. On an
     *          already-established TLS 1.3 link the current session carries the key-schedule
     *          context, so `SSL_set_session(ssl, NULL)` desynchronises the peers: the next write
     *          emits records the peer cannot authenticate and it aborts with
     *          "decryption failed or bad record mac". It only breaks once a NewSessionTicket has
     *          been processed and installed, so the damage is timing-dependent and a call on a live
     *          connection can look harmless for a long time before it does not.
     */
    bool disable_session_resumption() noexcept;

    /**
     * @brief Request OCSP stapling from the server for this connection (client-side).
     * @details Call before the SSL handshake. If the `SSL` handle is not minted yet (a socket built from an
     *          `ssl::Context`), the request is DEFERRED and applied when the handle is created at connect.
     * @param enable true to request OCSP stapling; false to withdraw this connection's own request (a deferred one, or
     *               one already set on the handle). It never withdraws the context's: on a context whose
     *               `Context::on_ocsp_response` is set, every connection asks for a staple and `false` leaves it asked,
     *               because a connection that does not ask never reaches the context's verdict (fail-closed).
     * @return true when the request is applied or deferred; false only if OpenSSL refused it on an existing handle.
     * @note The response is judged by the context's `Context::on_ocsp_response` (which also asks for it on every connection
     *       of that context, so this call is then redundant) or by the raw `qb::io::ssl::set_ocsp_stapling_client_callback`.
     */
    bool request_ocsp_stapling(bool enable = true) noexcept;

    /**
     * @brief Get the peer's full certificate chain.
     * @return A vector of qb::io::ssl::Certificate structures, representing the chain.
     *         The first certificate in the vector is the peer's end-entity certificate,
     *         followed by intermediate CAs. The vector is empty if not connected,
     *         no chain is available, or an error occurs.
     */
    std::vector<qb::io::ssl::Certificate> get_peer_certificate_chain() const;

    /**
     * @brief Retrieves the current SSL session from this connection.
     * @details This session can be cached by the client and later used with `set_session()`
     *          on a new connection to the same server to attempt session resumption.
     *          The caller is responsible for freeing the returned session using `qb::io::ssl::free_session()`
     *          when it is no longer needed.
     * @return A qb::io::ssl::Session object. If no session is available or an error occurs,
     *         the returned Session object will be !is_valid().
     * @note The session should typically be retrieved after a successful handshake and before disconnect.
     */
    qb::io::ssl::Session get_session() const noexcept;

    /**
     * @brief Sets an SSL session to be used for resumption on this connection (client-side).
     * @details Must be called before the SSL handshake (e.g., before `connect()` or `connected()`).
     *          The provided session should be one previously obtained from `get_session()` from a connection
     *          to the same server and subsequently stored by the application.
     * @param session The qb::io::ssl::Session object to attempt to resume.
     * @return true when the session is accepted — applied to the `SSL` handle if one already exists, otherwise
     *         DEFERRED (held with its own reference and applied when the handle is minted at connect, e.g. a
     *         socket built from an `ssl::Context`); false only if the session is invalid.
     * @note Setting a session does not guarantee resumption; the server must also agree.
     */
    bool set_session(qb::io::ssl::Session &session) noexcept;

    /**
     * @brief Request Post-Handshake Authentication from the server (client-side, TLS 1.3+).
     * @details This function initiates a post-handshake authentication request if the connection
     *          is TLS 1.3 or newer. The server must be configured to support PHA.
     *          The call is non-blocking; the application should monitor the connection for the server's response
     *          (e.g. CertificateRequest) through standard read/write mechanisms or SSL info callbacks.
     * @return true if the PHA request was successfully initiated, false on error (e.g., not TLS 1.3,
     *         SSL handle not valid, OpenSSL version too old, or PHA already in progress).
     */
    bool request_client_post_handshake_auth() noexcept;

    /**
     * @brief Set the Server Name Indication (SNI) hostname for this SSL connection.
     * @details Must be called before the SSL handshake. The value is cached on the socket and
     *          applied to the underlying `SSL` object as soon as it exists, so it is valid to
     *          call this before `connect()` / `n_connect()` create the `SSL` handle.
     *          This overrides any SNI set by connect methods if called after them but before handshake.
     * @param hostname The hostname to use for SNI.
     * @return true when the hostname is accepted — cached for the pending handshake and, if the `SSL` handle
     *         already exists, applied to it; false if @p hostname is empty (or applying to an existing handle failed), and
     *         when there is no memory for it, the setting made before kept.
     */
    bool set_sni_hostname(const std::string &hostname) noexcept;

    /**
     * @brief Set the ALPN protocols to offer for this specific SSL connection (client-side).
     * @details Must be called before the SSL handshake. The offered protocol list is cached on
     *          the socket and applied to the `SSL` object once it exists, so callers may set it
     *          before `connect()` / `n_connect()`. Overrides ALPN protocols set on the SSL_CTX
     *          for this connection.
     * @param protocols A vector of protocol strings (e.g., {"h2", "http/1.1"}).
     * @return true when the protocols are accepted — cached for the pending handshake and, if the `SSL` handle
     *         already exists, applied to it; false if @p protocols is empty (or applying to an existing handle failed), and
     *         when there is no memory for them, the list set before kept.
     */
    bool set_alpn_protocols(const std::vector<std::string> &protocols) noexcept;

    /**
     * @brief Set a custom X.509 certificate verification callback and mode for this SSL connection.
     * @details Must be called before the SSL handshake. Overrides the verification settings from the SSL_CTX.
     * @param callback A user-defined callback function. Signature: `int callback(int preverify_ok, X509_STORE_CTX *x509_ctx)`.
     *                 Return 1 for success, 0 for failure.
     * @param verification_mode The verification mode (e.g., SSL_VERIFY_PEER).
     * @return true if the callback and mode were set on the SSL handle, false otherwise.
     */
    bool set_verify_callback(int (*callback)(int, X509_STORE_CTX *), int verification_mode) noexcept;

    /**
     * @brief Set the maximum verification depth for the peer certificate chain for this SSL connection.
     * @details Must be called before the SSL handshake. Overrides the depth set on the SSL_CTX.
     * @param depth The maximum number of intermediate CA certificates that may be traversed.
     * @return true if the depth was set successfully and an SSL handle exists, false otherwise.
     */
    bool set_verify_depth(int depth) noexcept;

    /**
     * @brief Disable TLS peer verification for connections made on the
     *        SSL context that qb-io creates automatically.
     * @details qb-io is **secure by default**: when it builds the client
     *          `SSL_CTX` itself (the usual `connect()` / `n_connect()` /
     *          async-connector path), it loads the system trust store, enables
     *          `SSL_VERIFY_PEER`, and checks the server certificate against the
     *          target hostname (or IP). Call this **before** `connect()` /
     *          `n_connect()` to opt out — e.g. for self-signed certificates in
     *          tests, certificate pinning handled elsewhere, or trusted private
     *          channels.
     * @warning Disabling verification removes protection against
     *          man-in-the-middle attacks. Only use it when the channel is
     *          trusted through other means.
     * @note `init(SSL*)` adopts the handle. On a fresh socket, client setup later
     *       applies qb-io's peer-verification mode and hostname target. OpenSSL
     *       retains an already-installed verification callback when qb passes a
     *       null callback while setting that mode.
     */
    void set_insecure() noexcept;

    /**
     * @brief Whether peer verification is enabled for the auto-created context.
     * @return `true` (default) unless `set_insecure()` was called.
     */
    [[nodiscard]] bool verify_peer() const noexcept;

    /**
     * @brief Access the value-semantic TLS context bound to this socket (falsy if none / auto-context).
     */
    [[nodiscard]] const qb::io::ssl::Context &context() const noexcept;

    /**
     * @brief Set this connection's SNI + hostname-verification target (chainable). Call before connecting.
     * @return `*this` for fluent chaining.
     */
    socket &sni(std::string hostname) noexcept;

    /**
     * @brief Offer this connection's ALPN protocols (chainable), overriding any set on the context.
     * @return `*this` for fluent chaining.
     */
    socket &alpn(std::vector<std::string> protocols) noexcept;

    /**
     * @brief Resume a previously saved TLS session on this connection (chainable). Call before connecting.
     * @return `*this` for fluent chaining.
     */
    socket &resume(qb::io::ssl::Session session) noexcept;

    /**
     * @brief Opt this connection out of peer verification (chainable). Equivalent to `set_insecure()`.
     * @return `*this` for fluent chaining.
     */
    socket &insecure() noexcept;

    inline int
    do_handshake() noexcept {
        return handCheck();
    }

private:
    /**
     * @brief Release the owned `SSL` (shared teardown for the destructor and move-assignment).
     * @details `SSL_free` (via the `unique_ptr` deleter) drops this `SSL`'s reference to its
     *          reference-counted `SSL_CTX`; the socket never calls `SSL_CTX_free` directly. The context
     *          is destroyed automatically once its last referencing `SSL` — and, for the `ssl::Context`
     *          path, the last `Context` copy — is gone, so a shared/caller-provided context is never
     *          torn out from under its other users.
     */
    void release_ssl_() noexcept;

    /// Where a connect begins: the record of an earlier connection cleared. The connector calls
    /// it for a STARTTLS connect, which reaches this socket only at its upgrade.
    void begin_connect_() noexcept;

    /// Which part of the TLS setup was refused: the record's detail for `ssl::error::setup_failed`.
    enum setup_refusal : int { setup_context_not_ok = 1, setup_session_refused = 2, setup_setting_refused = 3 };

    /// The TLS setup refused before any handshake (`how`), recorded -- OpenSSL's `reason` when the refused step queued
    /// one, in "qb.ssl" whatever its library, else `ssl::error::setup_failed` --; the socket ended as a failed handshake
    /// ends it (shut down, its descriptor kept), THEN the thread's error set to the marker: the teardown's answer is
    /// never what the caller reads. Returns -1.
    int setup_refused_(setup_refusal how, unsigned long reason) noexcept;

    /// -1 with `error` as the thread's last error: a public call that fails with no call of its own failing tells a value
    /// of qb's -- ENOTCONN with no TLS session, EADDRNOTAVAIL with no address, EAFNOSUPPORT, ENOMEM.
    static int fail_with_(int error) noexcept;
    /// The answer to `ssl::attach_socket()` refusing: EBADF for a descriptor this socket does not hold, else ENOMEM.
    int not_attached_() noexcept;
};

} // namespace qb::io::tcp::ssl

#endif // QB_IO_TCP_SSL_SOCKET_H_
