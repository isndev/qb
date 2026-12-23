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
 *     error queue, and leaves that queue as it found it -- but where OpenSSL empties it itself: identity()
 *     and Context::server() (its chain loader, before it reads), trust_system() and Context::client() (its
 *     store loader, once it loaded).
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup Tests
 */

#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>
#include <string>
#include <utility>

#include <gtest/gtest.h>

#include <openssl/err.h>
#include <openssl/sslerr.h>

#include <qb/io/crypto.h>
#include <qb/io/tcp/ssl/context.h>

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
    const std::pair<const char *, std::function<void(Context &)>> rows[] = {
        {"curves(), an unknown group", [](Context &ctx) { ctx.curves("not-a-curve"); }},
        {"ciphers(), no cipher matched", [](Context &ctx) { ctx.ciphers("not-a-real-cipher"); }},
        {"trust(), a file that is not there", [](Context &ctx) { ctx.trust("does-not-exist-ca.pem"); }},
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
