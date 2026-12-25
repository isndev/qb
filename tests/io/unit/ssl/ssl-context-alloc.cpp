/**
 * @file qb/tests/io/unit/ssl/ssl-context-alloc.cpp
 * @brief A TLS context one of whose allocations is refused is freed (Huly QB-1284).
 *
 * `Context::client()` and `Context::server()` make an SSL_CTX, then the state qb keeps on it, then the shared pointer
 * that owns it. Each allocation of a call is made to fail in turn, from the first, until a run reaches none -- the
 * control, which hands back a working context: a call that throws leaves no SSL_CTX behind, and one that returns a
 * context leaves none once that context is gone. So do `Context::adopt()` and `Context::share()`, which wrap an SSL_CTX a
 * program made, and `create_server_context()`, which makes one; and a context that failed is copied with its reason and
 * asks for no memory. The contexts alive are counted by OpenSSL itself, through the ex-data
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
#include <string>
#include <utility>

#include <openssl/ssl.h>

#include <gtest/gtest.h>

#include <qb/io/tcp/ssl/context.h>
#include <qb/io/tcp/ssl/socket.h>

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
        static const int counted = SSL_CTX_get_ex_new_index(0, nullptr, &context_made, nullptr, &context_freed);
        ASSERT_GE(counted, 0);                // once a process, however many times the suite is run: a second index counts each one twice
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

    /// An SSL_CTX the case makes with OpenSSL, as a program that hands one over does.
    static SSL_CTX *
    raw_context() {
        SSL_CTX *const raw = SSL_CTX_new(TLS_client_method());
        EXPECT_NE(raw, nullptr);
        return raw;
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

// The reference a program hands over is freed with the wrap that is refused...
TEST_F(SslContextAlloc, AnAdoptedContextRefusedAnAllocationIsFreed) {
    each_allocation_refused([] {
        const int after = std::exchange(countdown, -1); // the program's own call is not refused
        SSL_CTX  *raw   = raw_context();
        countdown       = after;
        return Context::adopt(raw);
    });
}

// ... and the one it shares stays its own.
TEST_F(SslContextAlloc, ASharedContextRefusedAnAllocationIsItsOwnersStill) {
    const int      before = alive.load();
    SSL_CTX *const raw    = raw_context();
    int            threw  = 0;
    for (int nth = 0;; ++nth) {
        ASSERT_LT(nth, max_allocations) << "the control was never reached";
        fired     = false;
        countdown = nth;
        try {
            const Context shared = Context::share(raw);
            countdown            = -1;
            EXPECT_EQ(shared.native(), raw);
        } catch (std::bad_alloc const &) {
            ++threw;
        }
        countdown = -1;
        EXPECT_EQ(alive.load(), before + 1) << "allocation " << nth << " refused: the owner's context is gone";
        if (!fired)
            break;
    }
    EXPECT_GE(threw, 1) << "the premise: a wrap asks for memory";
    SSL_CTX_free(raw);
    EXPECT_EQ(alive.load(), before) << "a refused wrap kept a reference";
}

// The free function that makes a server's SSL_CTX reads two files under names it makes.
TEST_F(SslContextAlloc, AServersRawContextRefusedAnAllocationIsFreed) {
    ASSERT_TRUE(qb::io::test::require_ssl_files());
    const std::filesystem::path cert  = qb::io::test::ssl_resource_path("cert.pem");
    const std::filesystem::path key   = qb::io::test::ssl_resource_path("key.pem");
    int                         threw = 0;
    for (int nth = 0;; ++nth) {
        ASSERT_LT(nth, max_allocations) << "the control was never reached";
        const int before = alive.load();
        fired            = false;
        countdown        = nth;
        try {
            SSL_CTX *const made = qb::io::ssl::create_server_context(TLS_server_method(), cert, key);
            countdown           = -1;
            EXPECT_TRUE(made != nullptr || fired);
            SSL_CTX_free(made);
        } catch (std::bad_alloc const &) {
            ++threw;
        }
        countdown = -1;
        EXPECT_EQ(alive.load(), before) << "allocation " << nth << " refused: an SSL_CTX was left to nobody";
        if (!fired)
            break;
    }
    EXPECT_GE(threw, 1) << "the premise: a file's name asks for memory";
}

// A context that failed is copied with what it says, and the copy asks for no memory: Context's copy is noexcept.
TEST_F(SslContextAlloc, AFailedContextIsCopiedWithoutMemory) {
    const Context failed = Context::server("no-certificate-of-this-name.pem", "no-key-of-this-name.pem");
    ASSERT_FALSE(failed.ok());
    const std::string says = failed.error();
    ASSERT_FALSE(says.empty());
    Context assigned = Context::client();
    fired            = false;
    countdown        = 0;
    const Context copy(failed);
    assigned  = failed;
    countdown = -1;
    EXPECT_FALSE(fired) << "a copy asked for memory";
    EXPECT_FALSE(copy.ok());
    EXPECT_EQ(copy.error(), says);
    EXPECT_FALSE(assigned.ok());
    EXPECT_EQ(assigned.error(), says);
}

} // namespace ssl_context_alloc_test
