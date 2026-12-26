/**
 * @file qb/io/tcp/ssl/listener.cpp
 * @brief Implementation of SSL/TLS listener functionality: secure listener operations in the QB framework -- accepting
 *        incoming secure connections and establishing their SSL/TLS sessions with proper certificate handling and
 *        encryption setup.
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

#include <utility>
#include <qb/io.h>        // QB_LOG_CRIT, QB_LOG_DEBUG: a refused session's line
#include <qb/io/crypto.h> // qb::detail::openssl_error_scope
#include <qb/io/tcp/ssl/listener.h>
#include <openssl/err.h> // a refused session's reason

namespace qb::io::tcp::ssl {

listener::~listener() noexcept {}

listener::listener() noexcept {}

listener::listener(qb::io::ssl::Context ctx) noexcept
    : _ctx(std::move(ctx)) {}

void
listener::init(SSL_CTX *ctx) {
    // TRANSFER the caller's single reference into the value-semantic context (matches the historical
    // `reset(ctx)` ownership: the listener frees it on teardown; the caller must not).
    _ctx = qb::io::ssl::Context::adopt(ctx);
}

void
listener::init(qb::io::ssl::Context ctx) noexcept {
    _ctx = std::move(ctx);
}

bool
listener::reload_context(qb::io::ssl::Context ctx) noexcept {
    if (!ctx)
        return false; // a renewal that failed to load keeps the certificate being served
    // The connections already accepted hold their own reference on the previous SSL_CTX (SSL_new up-refs it):
    // dropping ours here frees it only with the last of them.
    _ctx = std::move(ctx);
    return true;
}

namespace {

/// An accepted connection whose TLS session was refused -- `SSL_new()`, the server state or the socket's attach --:
/// logged with OpenSSL's reason (`reason`: accepted_session() read it and removed it from the queue, so that it does
/// not travel to the next connection's failure), the connection closed, and THEN the thread's error set to
/// ECONNABORTED -- what `accept()` means by a connection aborted before the acceptor got it, true whatever refused the
/// session; the acceptor goes on with the next. A listener given no context refuses every connection, and a peer opens
/// them at will: its misconfiguration is one critical line, at its first refusal (`told`); every later one, and a
/// refusal of a connection's own (an allocation, an attach), a debug line (Huly QB-1284). Returns -1, as 3.3.0 did for a
/// refused session: the value told is the slot's alone.
int
abort_accepted(tcp::socket &sock, unsigned long const reason, bool const no_context, bool &told) noexcept {
    try {
        [[maybe_unused]] const char *const text = reason != 0 ? ERR_reason_error_string(reason) : nullptr;
        if (no_context && !told) {
            told = true;
            QB_LOG_CRIT("TLS listener: it was given no TLS context, and refuses every connection it accepts -- each aborted"
                        << (text ? std::string(" (") + text + ")" : std::string()) << "; told once, each later refusal at the debug level");
        } else
            QB_LOG_DEBUG("TLS listener: the session of an accepted connection was refused" << (text ? std::string(": ") + text : std::string())
                                                                                           << "; the connection is aborted");
    } catch (...) {
        // the line could not be built: the abort goes on
    }
    sock.close();
    qb::io::socket::set_last_errno(ECONNABORTED);
    return -1;
}

/// The TLS session of an accepted connection, in the server state and attached to `descriptor`; nullptr when OpenSSL
/// refuses it, `reason` then the newest entry it queued. A connection accepted or refused leaves the thread's queue as
/// it found it: 3.3.0 left an entry there for each one accepted, and a thread that only accepts never emptied it.
/// SSL_set_accept_state() returns nothing: an allocation refused inside it is told by the queue alone, and leaves a
/// session whose next use reads a null pointer inside libssl -- such a session is let go of.
///
/// The ordinary thread's queue is empty: ERR_set_mark() answers 0 there and sets nothing, and nothing is there to keep.
/// Three calls into the queue then: that one, one after the state, one after the attach; whatever they find is this
/// accept's. When one finds something -- the state's refusal, or an entry a step left while it was served, which may
/// say the same -- the session is let go of, the queue emptied, and the accept made again as below: never the state
/// asked twice of one session.
///
/// With entries of the program's in the queue, under a scope -- a mark (crypto.h) --: what OpenSSL queues is the
/// session's and goes with the scope, the program's entries and marks stay. The state call has a scope of its own:
/// what stands above ITS mark is what it queued, whatever a served SSL_new() left before it, the same code included.
SSL *
accepted_session(SSL_CTX *const context, ::socket_type const descriptor, unsigned long &reason) noexcept {
    if (ERR_set_mark() == 0) {
        SSL *const session = SSL_new(context);
        if (session != nullptr) {
            SSL_set_accept_state(session);
            if (ERR_peek_last_error() == 0 && qb::io::ssl::attach_socket(session, descriptor) && ERR_peek_last_error() == 0)
                return session;
        }
        SSL_free(session);
        ERR_clear_error(); // the queue was empty: emptied is as it was found
    } else {
        ERR_clear_last_mark(); // the question set a mark: the scope below sets its own
    }
    const qb::detail::openssl_error_scope errors;
    SSL *const                            session = SSL_new(context);
    reason                                        = 0;
    if (session != nullptr) {
        {
            const qb::detail::openssl_error_scope state;
            SSL_set_accept_state(session);
            reason = state.code();
        }
        if (reason == 0 && qb::io::ssl::attach_socket(session, descriptor))
            return session;
    }
    if (reason == 0)
        reason = errors.code();
    SSL_free(session);
    return nullptr;
}

} // namespace

ssl::socket
listener::accept() const noexcept {
    auto sock = tcp::listener::accept();
    if (!sock.is_open())
        return {};
    unsigned long reason  = 0;
    auto *const   session = accepted_session(ssl_handle(), sock.native_handle(), reason);
    if (session == nullptr) {
        static_cast<void>(abort_accepted(sock, reason, ssl_handle() == nullptr, _no_context_told));
        return {};
    }
    ssl::socket accepted{session, sock};
    accepted.awaits_its_peer_();
    return accepted;
}

int
listener::accept(ssl::socket &ssock) const noexcept {
    tcp::socket sock;
    auto        ret = tcp::listener::accept(sock);
    if (!ret) {
        unsigned long reason  = 0;
        auto *const   session = accepted_session(ssl_handle(), sock.native_handle(), reason);
        if (session == nullptr)
            return abort_accepted(sock, reason, ssl_handle() == nullptr, _no_context_told);
        ssock = ssl::socket{session, sock};
        ssock.awaits_its_peer_();
    }
    return ret;
}

[[nodiscard]] SSL_CTX *
listener::ssl_handle() const noexcept {
    return _ctx.native();
}

[[nodiscard]] const qb::io::ssl::Context &
listener::context() const noexcept {
    return _ctx;
}

bool
listener::load_ca_certificates_for_client_auth(const std::filesystem::path &ca_file_path) {
    if (!_ctx)
        return false;
    return qb::io::ssl::load_ca_certificates(_ctx.native(), ca_file_path);
}

bool
listener::load_ca_directory_for_client_auth(const std::filesystem::path &ca_dir_path) {
    if (!_ctx)
        return false;
    return qb::io::ssl::load_ca_directory(_ctx.native(), ca_dir_path);
}

bool
listener::set_cipher_list(const std::string &ciphers) {
    if (!_ctx)
        return false;
    return qb::io::ssl::set_cipher_list(_ctx.native(), ciphers);
}

bool
listener::set_ciphersuites_tls13(const std::string &ciphersuites) {
    if (!_ctx)
        return false;
    return qb::io::ssl::set_ciphersuites_tls13(_ctx.native(), ciphersuites);
}

bool
listener::set_tls_protocol_versions(int min_version, int max_version) {
    if (!_ctx)
        return false;
    return qb::io::ssl::set_tls_protocol_versions(_ctx.native(), min_version, max_version);
}

bool
listener::configure_mtls(const std::filesystem::path &client_ca_file_path, int verification_mode) {
    if (!_ctx)
        return false;
    return qb::io::ssl::configure_mtls_server_context(_ctx.native(), client_ca_file_path, verification_mode);
}

bool
listener::set_alpn_selection_callback(SSL_CTX_alpn_select_cb_func callback, void *arg) {
    if (!_ctx)
        return false;
    return qb::io::ssl::set_alpn_selection_callback_server(_ctx.native(), callback, arg);
}

bool
listener::enable_session_caching(long cache_size) {
    if (!_ctx)
        return false;
    return qb::io::ssl::enable_server_session_caching(_ctx.native(), cache_size);
}

bool
listener::set_custom_client_verify_callback(int (*callback)(int, X509_STORE_CTX *), int verification_mode) {
    if (!_ctx)
        return false;
    return qb::io::ssl::set_custom_verify_callback(_ctx.native(), callback, verification_mode);
}

bool
listener::set_ocsp_stapling_responder_callback(int (*callback)(SSL *s, void *arg), void *arg) {
    if (!_ctx)
        return false;
    return qb::io::ssl::set_ocsp_stapling_responder_server(_ctx.native(), callback, arg);
}

bool
listener::set_sni_selection_callback(int (*callback)(SSL *s, int *al, void *arg), void *arg) {
    if (!_ctx)
        return false;
    return qb::io::ssl::set_sni_hostname_selection_callback_server(_ctx.native(), callback, arg);
}

bool
listener::set_keylog_callback(SSL_CTX_keylog_cb_func callback) {
    if (!_ctx)
        return false;
    return qb::io::ssl::set_keylog_callback(_ctx.native(), callback);
}

bool
listener::configure_dh_parameters(const std::filesystem::path &dh_param_file_path) {
    if (!_ctx)
        return false;
    return qb::io::ssl::configure_dh_parameters_server(_ctx.native(), dh_param_file_path);
}

bool
listener::configure_ecdh_curves(const std::string &curve_names_list) {
    if (!_ctx)
        return false;
    return qb::io::ssl::configure_ecdh_curves_server(_ctx.native(), curve_names_list);
}

bool
listener::enable_post_handshake_auth() {
    if (!_ctx)
        return false;
    return qb::io::ssl::enable_post_handshake_auth_server(_ctx.native());
}

bool
listener::set_supported_alpn_protocols(const std::vector<std::string> &protocols) {
    if (!_ctx || protocols.empty())
        return false;
    // The accept-list goes on the context, which outlives this listener whenever it is shared or a connection
    // still holds it: a list the listener owned was freed under the select callback the context kept, and a
    // reload_context() rewrote the list of the context it left (Huly QB-308).
    return qb::io::ssl::set_alpn_protos_server(_ctx.native(), protocols);
}

int
listener::get_min_protocol_version() const {
    if (!_ctx)
        return 0;
    return static_cast<int>(SSL_CTX_get_min_proto_version(_ctx.native()));
}

int
listener::get_max_protocol_version() const {
    if (!_ctx)
        return 0;
    return static_cast<int>(SSL_CTX_get_max_proto_version(_ctx.native()));
}

int
listener::get_verify_mode() const {
    if (!_ctx)
        return -1;
    return SSL_CTX_get_verify_mode(_ctx.native());
}

int
listener::get_verify_depth() const {
    if (!_ctx)
        return -1;
    return SSL_CTX_get_verify_depth(_ctx.native());
}

long
listener::get_session_cache_mode() const {
    if (!_ctx)
        return -1;
    return SSL_CTX_get_session_cache_mode(_ctx.native());
}

long
listener::get_session_cache_size() const {
    if (!_ctx)
        return -1;
    return SSL_CTX_sess_get_cache_size(_ctx.native());
}

// uint64_t, not long -- see the note on listener::set_options in the header: `long` is 32-bit on
// Windows (LLP64), which truncates every SSL_OP_* flag above bit 31 to 0 and sign-extends bit 31
// into all of bits 31..63.
uint64_t
listener::set_options(uint64_t options_to_set) {
    if (!_ctx)
        return 0;
    return SSL_CTX_set_options(_ctx.native(), options_to_set);
}

uint64_t
listener::clear_options(uint64_t options_to_clear) {
    if (!_ctx)
        return 0;
    return SSL_CTX_clear_options(_ctx.native(), options_to_clear);
}

long
listener::set_session_timeout(long seconds) {
    if (!_ctx)
        return 0;
    return SSL_CTX_set_timeout(_ctx.native(), seconds);
}

bool
listener::set_info_callback(void (*callback)(const SSL *ssl, int type, int val)) {
    if (!_ctx)
        return false;
    SSL_CTX_set_info_callback(_ctx.native(), callback);
    return true;
}

bool
listener::set_msg_callback(void (*callback)(int write_p, int version, int content_type, const void *buf, size_t len, SSL *ssl, void *arg),
                           void *arg) {
    if (!_ctx)
        return false;
    SSL_CTX_set_msg_callback(_ctx.native(), callback);
    SSL_CTX_set_msg_callback_arg(_ctx.native(), arg);
    return true;
}

} // namespace qb::io::tcp::ssl
