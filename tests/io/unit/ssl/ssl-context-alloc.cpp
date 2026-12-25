/**
 * @file qb/tests/io/unit/ssl/ssl-context-alloc.cpp
 * @brief A TLS context one of whose allocations is refused is freed (Huly QB-1284).
 *
 * `Context::client()` and `Context::server()` make an SSL_CTX, then the state qb keeps on it, then the shared pointer
 * that owns it. Each allocation of a call is made to fail in turn, from the first, until a run reaches none -- the
 * control, which hands back a working context: a call that throws leaves no SSL_CTX behind, and one that returns a
 * context leaves none once that context is gone. The contexts alive are counted by OpenSSL itself, through the ex-data
 * callbacks it runs as an SSL_CTX is made and as it is freed.
 *
 * Alone in its binary: the cases replace the global allocation functions to make the Nth allocation of the calling
 * thread fail. Skipped under MSVC's debug standard library, whose noexcept std::string operations allocate.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup IO
 */

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <new>

#include <openssl/ssl.h>

#include <gtest/gtest.h>

#include <qb/io/tcp/ssl/context.h>

#include "../../shared/ssl_fixtures.h"
#include "qb_test_global_allocation.h" // the twenty global allocation forms, replaced: admit() below fails one

namespace ssl_context_alloc_test {

thread_local int  countdown = -1;    ///< -1: off; otherwise the allocations left before the one that fails.
thread_local bool fired     = false; ///< Whether the armed allocation was reached, and failed.

} // namespace ssl_context_alloc_test

bool
qb::test::global_allocation::admit(std::size_t) noexcept {
    using namespace ssl_context_alloc_test;
    if (countdown < 0 || countdown-- != 0)
        return true;
    fired = true;
    return false;
}

namespace ssl_context_alloc_test {

using qb::io::ssl::Context;

/// No call here makes more allocations than this; a loop that reaches it has lost its control.
constexpr int max_allocations = 256;

/// The SSL_CTX alive in the process, those made before the first call aside.
std::atomic<int> alive{0};

extern "C" {
static void
context_made(void *, void *, CRYPTO_EX_DATA *, int, long, void *) {
    ++ssl_context_alloc_test::alive;
}
static void
context_freed(void *, void *, CRYPTO_EX_DATA *, int, long, void *) {
    --ssl_context_alloc_test::alive;
}
}

class SslContextAlloc : public ::testing::Test {
protected:
    static void
    SetUpTestSuite() {
        ASSERT_GE(SSL_CTX_get_ex_new_index(0, nullptr, &context_made, nullptr, &context_freed), 0);
        static_cast<void>(Context::client()); // OpenSSL's own set-up, and the index of qb's state, before the first count
    }

    void
    SetUp() override {
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL != 0
        GTEST_SKIP() << "MSVC's debug standard library allocates a container proxy in noexcept string operations: an "
                        "injected failure there terminates in the library";
#endif
    }

    /// Runs @p make with each of its allocations refused in turn, until a run reaches none.
    template <typename Make>
    static void
    each_allocation_refused(Make const &make) {
        int refused = 0;
        for (int nth = 0;; ++nth) {
            ASSERT_LT(nth, max_allocations) << "the control was never reached";
            const int before = alive.load();
            bool      threw  = false;
            bool      works  = false;
            int       held   = 0;
            fired            = false;
            countdown        = nth;
            try {
                const Context made = make();
                countdown          = -1;
                works              = made.ok();
                held               = alive.load() - before;
            } catch (std::bad_alloc const &) {
                threw = true;
            }
            countdown = -1;
            EXPECT_EQ(alive.load(), before) << "allocation " << nth << " refused: an SSL_CTX was left to nobody";
            if (!fired) { // the control
                EXPECT_FALSE(threw);
                EXPECT_TRUE(works);
                EXPECT_EQ(held, 1) << "the premise: the count sees the context a call makes";
                break;
            }
            refused += threw;
        }
        EXPECT_GE(refused, 2) << "the premise: the state and the shared pointer are both asked for";
    }
};

TEST_F(SslContextAlloc, AClientContextRefusedAnAllocationIsFreed) {
    each_allocation_refused([] { return Context::client(); });
}

TEST_F(SslContextAlloc, AServerContextRefusedAnAllocationIsFreed) {
    ASSERT_TRUE(qb::io::test::require_ssl_files());
    const std::filesystem::path cert = qb::io::test::ssl_resource_path("cert.pem");
    const std::filesystem::path key  = qb::io::test::ssl_resource_path("key.pem");
    each_allocation_refused([&] { return Context::server(cert, key); });
}

} // namespace ssl_context_alloc_test
