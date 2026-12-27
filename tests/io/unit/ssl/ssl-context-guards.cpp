/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/ssl/ssl-context-guards.cpp
 * @brief Failure-state and bad-input guards of the value-semantic `qb::io::ssl::Context`.
 *
 * Pure unit tier — no socket, no handshake. Complements ssl-context-value.cpp (happy path) by
 * driving the *negative* configuration surface that the loopback/handshake tests never reach:
 *   - a Context that failed to build (bad cert/key) must treat EVERY subsequent fluent setter as a
 *     no-op (each setter early-returns on `!usable()`), leaving `ok()`/`error()` unchanged — proving
 *     the "never silently degrade to an insecure context" contract in context.cpp;
 *   - the documented empty-path / bad-string failures (`trust("")`, bogus cipher/curve/suite lists)
 *     transition a good context to `!ok()` with a meaningful `error()`;
 *   - a refused configuration names its own reason, whatever another call left in the thread's OpenSSL
 *     error queue -- the very entry its own refusal queues included --, and a configuration, refused or
 *     served, leaves that queue as it found it -- but where OpenSSL empties it itself: identity() and
 *     Context::server() (its chain loader, before it reads), trust_system() and Context::client() (its
 *     store loader, once it loaded);
 *   - a call with no place of its own for the reason -- the functions of `qb::io::ssl` that take an `SSL_CTX *`, the
 *     settings of a listener and of a socket -- leaves OpenSSL's entry when OpenSSL refuses it, and none when it is
 *     served or when qb refuses its argument (Huly QB-1395).
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup Tests
 */

#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <thread>
#include <utility>

#include <gtest/gtest.h>

#include <openssl/err.h>
#include <openssl/sslerr.h>

#include <qb/io/crypto.h>
#include <qb/io/tcp/ssl/context.h>
#include <qb/io/tcp/ssl/listener.h>
#include <qb/io/tcp/ssl/socket.h>

#include "../../shared/ssl_fixtures.h"

using qb::io::ssl::Context;
using qb::io::ssl::VerifyContext;
using qb::io::test::require_ssl_files;
using qb::io::test::ssl_resource_path;

static void
raise_reused_error_data(char *detail) {
    ERR_raise(ERR_LIB_USER, 41);
    ERR_set_error_data(detail, ERR_TXT_STRING);
}

/// A file of this run, in the test's own folder, holding `text`; removed with the object.
struct file_of_this_run {
    std::filesystem::path path;
    file_of_this_run(const char *name, const char *text)
        : path(std::filesystem::current_path() / name) {
        std::ofstream(path, std::ios::binary) << text;
    }
    ~file_of_this_run() {
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
    }
};

/// The 2048-bit group of RFC 7919 (ffdhe2048), as `openssl genpkey -genparam -algorithm DH -pkeyopt group:ffdhe2048`
/// writes it: parameters dh_params() loads.
constexpr char ffdhe2048[] = "-----BEGIN DH PARAMETERS-----\n"
                             "MIIBCAKCAQEA//////////+t+FRYortKmq/cViAnPTzx2LnFg84tNpWp4TZBFGQz\n"
                             "+8yTnc4kmz75fS/jY2MMddj2gbICrsRhetPfHtXV/WVhJDP1H18GbtCFY2VVPe0a\n"
                             "87VXE15/V8k1mE8McODmi3fipona8+/och3xWKE2rec1MKzKT0g6eXq8CrGCsyT7\n"
                             "YdEIqUuyyOP7uWrat2DX9GgdT0Kj3jlN9K5W7edjcrsZCwenyO4KbXCeAvzhzffi\n"
                             "7MA0BM0oNC9hkXL+nOmFg/+OTxIy7vKBg8P+OxtMb61zO7X8vC7CIAXFjvGDfRaD\n"
                             "ssbzSibBsu/6iGtCOGEoXJf//////////wIBAg==\n"
                             "-----END DH PARAMETERS-----\n";

TEST(SslContextGuards, ErrorScopeRecognizesAReplacementAtTheSameAddress) {
    char detail[32] = "before";
    ERR_clear_error();
    raise_reused_error_data(detail);
    const unsigned long planted  = ERR_peek_last_error();
    const char         *old_data = nullptr;
    int                 old_line = 0, old_flags = 0;
    ERR_peek_last_error_all(nullptr, &old_line, nullptr, &old_data, &old_flags);
    {
        const qb::detail::openssl_error_scope scope;
        ERR_clear_error();
        std::strcpy(detail, "after");
        raise_reused_error_data(detail);
        const char *data = nullptr;
        int         line = 0, flags = 0;
        EXPECT_EQ(ERR_peek_last_error_all(nullptr, &line, nullptr, &data, &flags), planted);
        EXPECT_EQ(data, old_data);
        EXPECT_EQ(line, old_line);
        EXPECT_EQ(flags, old_flags);
        EXPECT_EQ(scope.code(), planted) << "the replacement has the same addresses but different data text";
    }
    ERR_clear_error();
}

// A Context that failed to build (nonexistent cert+key) is !ok(); every fluent setter must be a
// no-op that leaves ok()/error() untouched (the `!usable()` early-return in each setter body).
TEST(SslContextGuards, FailedContextSettersAreNoOps) {
    Context broken = Context::server("does-not-exist-cert.pem", "does-not-exist-key.pem");
    ASSERT_FALSE(broken.ok()) << "a Context built from a missing cert/key must be falsy";
    const std::string original_error = broken.error();
    EXPECT_FALSE(original_error.empty());

    // Chain every setter; each must early-return on the failed context (no crash, no state change).
    broken.trust("some/ca")
        .identity("cert.pem", "key.pem")
        .dh_params("dh.pem")
        .ciphers("ECDHE-RSA-AES128-GCM-SHA256")
        .ciphersuites("TLS_AES_128_GCM_SHA256")
        .curves("X25519:P-256")
        .session_cache(64)
        .alpn({"h2", "http/1.1"})
        .on_keylog([](std::string_view) {})
        .on_verify([](bool preverified, VerifyContext &) { return preverified; })
        .on_sni([](std::string_view) { return Context::client(); });

    EXPECT_FALSE(broken.ok()) << "setters must not resurrect a failed context";
    EXPECT_EQ(broken.error(), original_error) << "a no-op setter must not alter the recorded error";
}

// trust("") is the documented empty-path failure.
TEST(SslContextGuards, ClientTrustEmptyPathFails) {
    Context ctx = Context::client();
    ASSERT_TRUE(ctx.ok()) << "a default client Context must be usable";

    ctx.trust("");
    EXPECT_FALSE(ctx.ok());
    EXPECT_NE(ctx.error().find("empty path"), std::string::npos) << "error must name the empty-path cause";
}

// Bogus TLS<=1.2 cipher list, TLS1.3 ciphersuites, and ECDH group list each fail a good context.
TEST(SslContextGuards, GoodClientRejectsBogusCryptoStrings) {
    {
        Context ctx = Context::client();
        ASSERT_TRUE(ctx.ok());
        ctx.ciphers("not-a-real-cipher");
        EXPECT_FALSE(ctx.ok()) << "an unmatched cipher list must fail the context";
    }
    {
        Context ctx = Context::client();
        ASSERT_TRUE(ctx.ok());
        ctx.ciphersuites("TLS_NOT_A_SUITE");
        EXPECT_FALSE(ctx.ok()) << "a bogus TLS1.3 ciphersuite must fail the context";
    }
    {
        Context ctx = Context::client();
        ASSERT_TRUE(ctx.ok());
        ctx.curves("not-a-curve");
        EXPECT_FALSE(ctx.ok()) << "an unknown ECDH group must fail the context";
    }
}

// server() with a valid cert but a nonexistent key file fails to load the identity.
TEST(SslContextGuards, ServerWithMissingKeyFails) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");
    Context ctx = Context::server(ssl_resource_path("cert.pem"), "does-not-exist-key.pem");
    EXPECT_FALSE(ctx.ok()) << "a missing private key must yield a falsy server Context";
    EXPECT_FALSE(ctx.error().empty());
}

// A configuration call OpenSSL refuses names its own reason in error() -- the text it names from an empty queue --,
// never an entry another call left in the thread's queue: a TLS call that failed on the thread leaves its entries there
// for the application to read. And the queue is left as the call found it, the application's mark included. OpenSSL
// refuses an unknown group with nothing queued (3.0.2, 3.5.7, 3.6.3): the context named the queue's newest entry,
// whoever queued it, and emptied the queue whole (Huly QB-1284). The entries are raised by hand. Each context is built
// first: building one empties the queue (OpenSSL's default store loader does).
TEST(SslContextGuards, ARefusedConfigurationNamesItsOwnReasonAndLeavesTheQueueAsItFoundIt) {
    const file_of_this_run                                        junk("ssl-context-guards-junk.pem", "no parameters here\n");
    const std::pair<const char *, std::function<void(Context &)>> rows[] = {
        {"curves(), an unknown group", [](Context &ctx) { ctx.curves("not-a-curve"); }},
        {"ciphers(), no cipher matched", [](Context &ctx) { ctx.ciphers("not-a-real-cipher"); }},
        {"ciphersuites(), no suite of that name", [](Context &ctx) { ctx.ciphersuites("TLS_NOT_A_SUITE"); }},
        {"trust(), a file that is not there", [](Context &ctx) { ctx.trust("does-not-exist-ca.pem"); }},
        {"dh_params(), a file that is not there", [](Context &ctx) { ctx.dh_params("does-not-exist-dh.pem"); }},
        {"dh_params(), a file that holds no parameters", [&junk](Context &ctx) { ctx.dh_params(junk.path); }},
    };
    for (auto const &row : rows) {
        SCOPED_TRACE(row.first);
        Context alone = Context::client();
        ASSERT_TRUE(alone.ok());
        ERR_clear_error();
        row.second(alone);
        ASSERT_FALSE(alone.ok()) << "the configuration was not refused: the case proves nothing";
        EXPECT_EQ(ERR_peek_error(), 0ul) << "the refusal left what it queued";
        Context after = Context::client();
        ASSERT_TRUE(after.ok());
        // What a TLS call that failed on the thread leaves, raised by hand: the application's entry under its mark,
        // then the SSL library's reason.
        ERR_clear_error();
        ERR_raise_data(ERR_LIB_USER, 41, "planted: the application's own");
        ASSERT_EQ(ERR_set_mark(), 1);
        ERR_raise(ERR_LIB_SSL, SSL_R_WRONG_VERSION_NUMBER);
        const unsigned long newest = ERR_peek_last_error();
        row.second(after);
        std::cout << "[ CONTEXT  ] " << row.first << ": from an empty queue \"" << alone.error()
                  << "\"; after entries planted as a failed TLS call leaves them \"" << after.error() << "\"\n";
        EXPECT_EQ(after.error(), alone.error()) << "the configuration named an entry it did not queue";
        EXPECT_EQ(ERR_peek_last_error(), newest) << "the newest entry is no longer the one the failed call left";
        EXPECT_EQ(ERR_pop_to_mark(), 1) << "the application's mark is gone from the queue";
        EXPECT_EQ(ERR_GET_REASON(ERR_get_error()), 41) << "the application's entry is gone from the queue";
        EXPECT_EQ(ERR_peek_error(), 0ul);
        ERR_clear_error();
    }
}

// A configuration OpenSSL serves leaves the queue as it found it too: what OpenSSL queued while it served the call --
// loading DH parameters queues entries of the decoders it tried first -- goes with the scope, and nothing the call found
// is taken. Each context is built first: building one empties the queue.
TEST(SslContextGuards, AServedConfigurationLeavesTheQueueAsItFoundIt) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");
    const file_of_this_run                                        group("ssl-context-guards-ffdhe2048.pem", ffdhe2048);
    const std::pair<const char *, std::function<void(Context &)>> rows[] = {
        {"min_version(), max_version()",
         [](Context &ctx) { ctx.min_version(qb::io::ssl::TlsVersion::v1_2).max_version(qb::io::ssl::TlsVersion::v1_3); }},
        {"trust(), the shipped certificate", [](Context &ctx) { ctx.trust(ssl_resource_path("cert.pem")); }},
        {"alpn()", [](Context &ctx) { ctx.alpn({"h2", "http/1.1"}); }},
        {"ciphers(), ciphersuites(), curves()",
         [](Context &ctx) { ctx.ciphers("HIGH").ciphersuites("TLS_AES_128_GCM_SHA256").curves("X25519:P-256"); }},
        {"dh_params(), the 2048-bit group of RFC 7919", [&group](Context &ctx) { ctx.dh_params(group.path); }},
    };
    for (auto const &row : rows) {
        SCOPED_TRACE(row.first);
        Context alone = Context::client(), after = Context::client();
        ASSERT_TRUE(alone.ok() && after.ok());
        ERR_clear_error();
        row.second(alone);
        ASSERT_TRUE(alone.ok()) << "the configuration was refused: the case proves nothing: " << alone.error();
        EXPECT_EQ(ERR_peek_error(), 0ul) << "the served configuration left an entry";
        ERR_clear_error();
        ERR_raise_data(ERR_LIB_USER, 41, "planted: the application's own");
        ASSERT_EQ(ERR_set_mark(), 1);
        ERR_raise(ERR_LIB_SSL, SSL_R_WRONG_VERSION_NUMBER);
        const unsigned long newest = ERR_peek_last_error();
        row.second(after);
        EXPECT_TRUE(after.ok()) << after.error();
        EXPECT_EQ(ERR_peek_last_error(), newest) << "the newest entry is no longer the one the failed call left";
        EXPECT_EQ(ERR_pop_to_mark(), 1) << "the application's mark is gone from the queue";
        EXPECT_EQ(ERR_GET_REASON(ERR_get_error()), 41) << "the application's entry is gone from the queue";
        EXPECT_EQ(ERR_peek_error(), 0ul);
        ERR_clear_error();
    }
}

/// What a call left in the thread's queue above one entry of the application's, under its mark. Empties the queue.
enum class left { nothing, openssls_entry, openssls_entry_alone, the_queue_empty, something_else };

const char *
said(left const what) {
    return what == left::nothing                ? "nothing"
           : what == left::openssls_entry       ? "OpenSSL's entry above the application's"
           : what == left::openssls_entry_alone ? "OpenSSL's entry, the application's gone"
           : what == left::the_queue_empty      ? "an empty queue"
                                                : "something else";
}

left
left_by(std::function<void()> const &call) {
    ERR_clear_error();
    ERR_raise(ERR_LIB_USER, 41);
    if (ERR_set_mark() != 1)
        return left::something_else;
    call();
    const unsigned long newest = ERR_peek_last_error();
    const bool          marked = ERR_pop_to_mark() == 1;
    const bool          kept   = ERR_GET_LIB(ERR_peek_error()) == ERR_LIB_USER && ERR_GET_REASON(ERR_get_error()) == 41;
    const bool          alone  = ERR_peek_error() == 0;
    ERR_clear_error();
    if (newest == 0)
        return left::the_queue_empty;
    if (ERR_GET_LIB(newest) != ERR_LIB_USER)
        return !marked ? left::openssls_entry_alone : kept && alone ? left::openssls_entry : left::something_else;
    return marked && kept && alone ? left::nothing : left::something_else;
}

// A call that answers a bool or a null pointer alone leaves OpenSSL's reason in the queue, where its caller reads it as
// after OpenSSL's own call; served, it leaves nothing, and an argument qb refuses itself queues nothing. The functions
// of qb::io::ssl, the settings of a listener, which are they on its context, and those of a socket that has its session.
// `empties`: OpenSSL's chain loader, which empties the queue before it reads. `mute`: OpenSSL refuses it without a word.
TEST(SslContextGuards, ACallWithNoPlaceForItsReasonLeavesOpenSslsEntryWhenRefusedAndNoneWhenServed) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");
    using namespace qb::io::ssl;
    const std::filesystem::path cert = ssl_resource_path("cert.pem"), key = ssl_resource_path("key.pem"), missing = "does-not-exist.pem";
    const file_of_this_run      group("ssl-context-guards-ffdhe2048-raw.pem", ffdhe2048);
    const Context               context = Context::server(cert, key);
    ASSERT_TRUE(context.ok()) << context.error();
    SSL_CTX *const             ctx = context.native();
    qb::io::tcp::ssl::listener listener{Context::server(cert, key)};
    qb::io::tcp::ssl::socket   socket;
    socket.init(SSL_new(ctx));
    ASSERT_NE(socket.ssl_handle(), nullptr);
    const auto made = [](SSL_CTX *const what) {
        SSL_CTX_free(what);
        return what != nullptr;
    };
    struct row {
        const char           *what;
        std::function<bool()> refused, served, by_qb; ///< by_qb: refused by qb, for its argument; empty: there is none
        bool                  empties = false, mute = false;
    };
    const row rows[] = {
        {"create_server_context()", [&] { return made(create_server_context(TLS_server_method(), missing, key)); },
         [&] { return made(create_server_context(TLS_server_method(), cert, key)); },
         [&] { return made(create_server_context(nullptr, cert, key)); }, true},
        {"create_client_context()",
         {},
         [&] { return made(create_client_context(TLS_client_method())); },
         [&] { return made(create_client_context(nullptr)); }},
        {"load_ca_certificates()", [&] { return load_ca_certificates(ctx, missing); }, [&] { return load_ca_certificates(ctx, cert); },
         [&] { return load_ca_certificates(ctx, ""); }},
        {"load_ca_directory()", {}, [&] { return load_ca_directory(ctx, cert.parent_path()); }, [&] { return load_ca_directory(ctx, ""); }},
        {"set_cipher_list()", [&] { return set_cipher_list(ctx, "not-a-real-cipher"); }, [&] { return set_cipher_list(ctx, "HIGH"); },
         [&] { return set_cipher_list(nullptr, "HIGH"); }},
        {"set_ciphersuites_tls13()", [&] { return set_ciphersuites_tls13(ctx, "TLS_NOT_A_SUITE"); },
         [&] { return set_ciphersuites_tls13(ctx, "TLS_AES_128_GCM_SHA256"); }, [&] { return set_ciphersuites_tls13(ctx, ""); }},
        {"set_tls_protocol_versions()", [&] { return set_tls_protocol_versions(ctx, 0x0999, 0); },
         [&] { return set_tls_protocol_versions(ctx, TLS1_2_VERSION, TLS1_3_VERSION); },
         [&] { return set_tls_protocol_versions(nullptr, TLS1_2_VERSION, 0); }, false, true},
        {"configure_mtls_server_context()", [&] { return configure_mtls_server_context(ctx, missing); },
         [&] { return configure_mtls_server_context(ctx, cert); }, [&] { return configure_mtls_server_context(nullptr, cert); }},
        {"configure_client_certificate()", [&] { return configure_client_certificate(ctx, missing, key); },
         [&] { return configure_client_certificate(ctx, cert, key); }, [&] { return configure_client_certificate(ctx, "", key); }, true},
        {"set_alpn_protos_client()", {}, [&] { return set_alpn_protos_client(ctx, {"h2"}); }, [&] { return set_alpn_protos_client(ctx, {}); }},
        {"set_alpn_protos_server()", {}, [&] { return set_alpn_protos_server(ctx, {"h2"}); }, [&] { return set_alpn_protos_server(ctx, {}); }},
        {"configure_dh_parameters_server()", [&] { return configure_dh_parameters_server(ctx, missing); },
         [&] { return configure_dh_parameters_server(ctx, group.path); }, [&] { return configure_dh_parameters_server(ctx, ""); }},
        {"configure_dh_parameters_server(), a file that holds none", [&] { return configure_dh_parameters_server(ctx, key); }, {}, {}},
        {"configure_ecdh_curves_server()", [&] { return configure_ecdh_curves_server(ctx, "not-a-curve"); },
         [&] { return configure_ecdh_curves_server(ctx, "X25519:P-256"); }, [&] { return configure_ecdh_curves_server(nullptr, "P-256"); },
         false, true},
        {"attach_socket()", {}, {}, [&] { return attach_socket(nullptr, 1); }},
        {"listener::load_ca_certificates_for_client_auth()", [&] { return listener.load_ca_certificates_for_client_auth(missing); },
         [&] { return listener.load_ca_certificates_for_client_auth(cert); },
         [&] { return listener.load_ca_certificates_for_client_auth(""); }},
        {"listener::set_cipher_list()", [&] { return listener.set_cipher_list("not-a-real-cipher"); },
         [&] { return listener.set_cipher_list("HIGH"); }, [&] { return listener.set_cipher_list(""); }},
        {"listener::set_ciphersuites_tls13()", [&] { return listener.set_ciphersuites_tls13("TLS_NOT_A_SUITE"); },
         [&] { return listener.set_ciphersuites_tls13("TLS_AES_128_GCM_SHA256"); }, [&] { return listener.set_ciphersuites_tls13(""); }},
        {"listener::configure_mtls()", [&] { return listener.configure_mtls(missing); }, [&] { return listener.configure_mtls(cert); },
         [&] { return qb::io::tcp::ssl::listener().configure_mtls(cert); }},
        {"listener::configure_dh_parameters()", [&] { return listener.configure_dh_parameters(missing); },
         [&] { return listener.configure_dh_parameters(group.path); }, [&] { return listener.configure_dh_parameters(""); }},
        {"socket::set_sni_hostname()", [&] { return socket.set_sni_hostname(std::string(300, 'a')); },
         [&] { return socket.set_sni_hostname("localhost"); }, [&] { return socket.set_sni_hostname(""); }},
        {"socket::set_alpn_protocols()", {}, [&] { return socket.set_alpn_protocols({"h2"}); }, [&] { return socket.set_alpn_protocols({}); }},
    };
    for (auto const &r : rows) {
        SCOPED_TRACE(r.what);
        bool answer = false;
        if (r.refused) {
            const left what = left_by([&] { answer = r.refused(); });
            std::cout << "[  QUEUE   ] " << r.what << " refused by OpenSSL leaves " << said(what) << '\n';
            EXPECT_FALSE(answer) << "the call was not refused: the case proves nothing";
            if (!r.mute || what != left::nothing) {
                EXPECT_EQ(what, r.empties ? left::openssls_entry_alone : left::openssls_entry) << said(what);
            }
        }
        if (r.served) {
            const left what = left_by([&] { answer = r.served(); });
            EXPECT_TRUE(answer) << "the call was refused: the case proves nothing";
            EXPECT_EQ(what, r.empties ? left::the_queue_empty : left::nothing) << "served, it leaves " << said(what);
        }
        if (r.by_qb) {
            const left what = left_by([&] { answer = r.by_qb(); });
            EXPECT_FALSE(answer) << "the argument was not refused: the case proves nothing";
            EXPECT_EQ(what, left::nothing) << "refused by qb, it leaves " << said(what);
        }
    }
}

// The application asked OpenSSL the same thing and was refused the same way: the newest entry a call finds is then the
// very one its own refusal queues, from the same line of OpenSSL with the same words. The call still names its reason:
// what it queued is what stands above the entry it found, whatever it says. set_cipher_list() is qb's raw helper, which
// answers a bool and leaves OpenSSL's reason in the queue for the application to read. On a thread of its own, whose
// queue was never used: a place that once held an entry keeps a flag of it, by which the two could be told apart by
// chance (Huly QB-1284).
TEST(SslContextGuards, ARefusalNamesItsReasonWhenTheThreadAlreadyHoldsTheSameOne) {
    Context alone = Context::client(), after = Context::client();
    ERR_clear_error();
    alone.ciphers("not-a-real-cipher");
    ASSERT_FALSE(alone.ok()) << "the configuration was not refused: the case proves nothing";
    bool          helper = true;
    unsigned long found = 0, first = 0, second = 1;
    std::thread([&] {
        helper = qb::io::ssl::set_cipher_list(after.native(), "not-a-real-cipher");
        found  = ERR_peek_last_error();
        after.ciphers("not-a-real-cipher");
        first  = ERR_get_error();
        second = ERR_get_error();
    }).join();
    ASSERT_FALSE(helper);
    ASSERT_NE(found, 0ul) << "the helper left no entry: the case proves nothing";
    EXPECT_EQ(after.error(), alone.error()) << "the refusal that repeats the entry found names no reason";
    EXPECT_EQ(first, found) << "the entry the helper left is gone";
    EXPECT_EQ(second, 0ul) << "the refused call left its own entry";
}

// identity() refused after the application's own identical refusal: OpenSSL's chain loader empties the queue before it
// reads, so the entry the scope found is gone when the refusal's own is queued, where it stood and with the same
// words. The refusal names its reason all the same.
TEST(SslContextGuards, AnIdentityRefusedAfterTheSameRefusalNamesItsReason) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");
    const std::string      cert = ssl_resource_path("cert.pem"), key = ssl_resource_path("key.pem"), missing = "does-not-exist.pem";
    const file_of_this_run junk("ssl-context-guards-junk-identity.pem", "no certificate here\n");
    const std::pair<std::string, std::string> rows[] = {{missing, key}, {junk.path.string(), key}, {cert, missing}, {cert, junk.path.string()}};
    for (auto const &row : rows) {
        SCOPED_TRACE(row.first + " + " + row.second);
        Context alone = Context::client(), after = Context::client();
        ERR_clear_error();
        alone.identity(row.first, row.second);
        ASSERT_FALSE(alone.ok()) << "the identity was not refused: the case proves nothing";
        ASSERT_NE(alone.error().find(": "), std::string::npos) << "no reason named from an empty queue: " << alone.error();
        for (int times = 1; times <= 3; ++times) {
            Context        again = Context::client();
            SSL_CTX *const own   = SSL_CTX_new(TLS_server_method());
            ASSERT_NE(own, nullptr);
            ERR_clear_error();
            for (int i = 0; i < times; ++i) // the application's own refused call, as identity() makes it
                if (SSL_CTX_use_certificate_chain_file(own, row.first.c_str()) == 1)
                    static_cast<void>(SSL_CTX_use_PrivateKey_file(own, row.second.c_str(), SSL_FILETYPE_PEM));
            ASSERT_NE(ERR_peek_last_error(), 0ul) << "the application's call left no entry: the case proves nothing";
            again.identity(row.first, row.second);
            EXPECT_EQ(again.error(), alone.error()) << "after the same refusal made " << times << " time(s)";
            EXPECT_EQ(ERR_peek_error(), 0ul);
            ERR_clear_error();
            SSL_CTX_free(own);
        }
    }
}

// Where OpenSSL empties the thread's queue itself, nothing the call found is left to keep: its chain loader
// (SSL_CTX_use_certificate_chain_file(), which identity() calls, and so Context::server()) clears the queue before it
// reads, refused or not; its default store's loader, in trust_system() and so in Context::client(), clears it once it
// loaded. Each row plants an application's entry under its mark and an SSL-library entry, as a failed TLS call leaves
// them, and then makes the one call -- identity() on a client context built before the planting --: the queue is empty
// after it, the mark gone; a refusal still names its own reason (Huly QB-1284).
TEST(SslContextGuards, IdentityAndAServerContextEmptyTheQueueAsOpenSslsChainLoaderDoes) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");
    const auto cert = ssl_resource_path("cert.pem"), key = ssl_resource_path("key.pem");
    struct row {
        const char           *what;
        bool                  refused;
        bool                  on_a_client_context; // identity() on Context::client(), else Context::server()
        std::filesystem::path key;
    };
    const row rows[] = {
        {"identity(), the shipped cert and key", false, true, key},
        {"identity(), a key file that is not there", true, true, "does-not-exist-key.pem"},
        {"Context::server(), the shipped cert and key", false, false, key},
        {"Context::server(), a key file that is not there", true, false, "does-not-exist-key.pem"},
    };
    for (auto const &r : rows) {
        SCOPED_TRACE(r.what);
        Context alone = r.on_a_client_context ? Context::client() : Context{};
        Context after = r.on_a_client_context ? Context::client() : Context{};
        ERR_clear_error();
        if (r.on_a_client_context)
            alone.identity(cert, r.key);
        else
            alone = Context::server(cert, r.key);
        ASSERT_EQ(alone.ok(), !r.refused) << "the call did not end as the row says: the case proves nothing";
        ERR_clear_error();
        ERR_raise_data(ERR_LIB_USER, 41, "planted: the application's own");
        ASSERT_EQ(ERR_set_mark(), 1);
        ERR_raise(ERR_LIB_SSL, SSL_R_WRONG_VERSION_NUMBER);
        ASSERT_NE(ERR_peek_error(), 0ul);
        if (r.on_a_client_context)
            after.identity(cert, r.key);
        else
            after = Context::server(cert, r.key);
        std::cout << "[ CONTEXT  ] " << r.what << ": ok " << after.ok() << ", \"" << after.error() << "\"; the queue's first after it "
                  << ERR_peek_error() << '\n';
        EXPECT_EQ(after.ok(), !r.refused);
        EXPECT_EQ(after.error(), alone.error()) << "the call named an entry it did not queue";
        EXPECT_EQ(ERR_peek_error(), 0ul) << "an entry is left: OpenSSL's chain loader no longer empties the queue";
        EXPECT_EQ(ERR_pop_to_mark(), 0) << "the application's mark is left: OpenSSL's chain loader no longer empties the queue";
        ERR_clear_error();
    }
}
