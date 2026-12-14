/**
 * @file unit/crypto/crypto-reachable-edges.cpp
 * @brief `qb::crypto` reachable-but-unexercised edge paths — pure logic, no engine.
 *
 * The crypto-primitives / kdf-and-tokens / asymmetric-keys suites already pin the happy
 * paths and the OpenSSL-internal failure branches that survive in production are tagged
 * `LCOV_EXCL_LINE` (allocation / context-creation failures that cannot be provoked through
 * the public API with valid inputs). What remained genuinely reachable yet untested were a
 * handful of *input-driven* branches in `crypto.cpp` that the other suites step over because
 * their fixtures are too small or too well-formed to enter them. This file targets exactly
 * those, asserting observable behaviour (not merely "it ran"):
 *
 *   - PBKDF2 with a non-positive iteration count: `PKCS5_PBKDF2_HMAC_SHA1` rejects
 *     `iterations <= 0`, and `crypto::pbkdf2` is `noexcept` — so the documented failure
 *     contract is an *empty* string (the buffer is cleared rather than returned with
 *     uninitialised key material). The neighbouring Pbkdf2RejectsInvalidKeySizes test only
 *     drives the `key_size <= 0` guard, which short-circuits *before* PKCS5 is ever called;
 *     this drives the PKCS5-returns-failure clear path itself.
 *   - `generate_secure_random_string` output properties for biased ranges. The separate
 *     crypto-random-refill executable owns the byte source and proves pool exhaustion.
 *   - `evp` chunked-stream digest loop: the streaming hash reads in `buffer_size` (128 KiB)
 *     chunks; inputs below that bound (every existing stream test uses a 20-byte string) run
 *     the read loop exactly once. A >128 KiB stream forces multiple `EVP_DigestUpdate` chunk
 *     iterations, and the result must still equal the one-shot string digest of the same
 *     bytes for MD5 / SHA-1 / SHA-256 / SHA-512 — a real divergence in the chunk-boundary
 *     handling would be caught here.
 *   - the thread's OpenSSL error queue as an operation finds it: a TLS call that failed on the thread leaves its
 *     entries there for the application to read, under the application's own marks (Huly QB-1284). A hot primitive
 *     that fails (crypto_modern.cpp) names the queue's newest entry -- the reason it queued itself, the text it names
 *     from an empty queue, when it queued one -- and takes nothing off the queue; a key operation
 *     (crypto_asymmetric.cpp) opens `qb::detail::openssl_error_scope`: it names only what its own call queued, and
 *     removes it, leaving what it found. The scope alone names only what was queued since it began, and removes it.
 *
 * No event loop, no socket, no daemon: a `unit` test (libcrypto is a link-time dependency).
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

#include <functional>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <openssl/err.h>
#include <openssl/evperr.h>
#include <openssl/sslerr.h>

#include <qb/io/crypto.h>

namespace {

/**
 * @brief Build a character range of the requested size from distinct, non-NUL bytes.
 *
 * A range size that is not a divisor of 256 makes the modulo-bias rejection threshold
 * `(256 / range_size) * range_size` strictly less than 256, so some random bytes are
 * rejected and the rejection-sampling loop in `generate_secure_random_string` actually
 * iterates. Size 129 in particular rejects roughly half of all draws (256 / 129 == 1,
 * threshold 129, so values 129..255 are discarded). This randomized case does not
 * prove pool exhaustion; crypto-random-refill supplies that deterministic witness.
 */
std::string
make_range(std::size_t size) {
    std::string range(size, '\0');
    for (std::size_t i = 0; i < size; ++i) {
        // Start at 1 so the range never contains a NUL (keeps the set/in-range checks
        // unambiguous); for size <= 255 this stays within a single byte.
        range[i] = static_cast<char>(static_cast<unsigned char>(i + 1));
    }
    return range;
}

// =============================================================================
// PBKDF2 — PKCS5 failure path (non-positive iteration count)
// =============================================================================

TEST(CryptoReachableEdgesTest, Pbkdf2RejectsNonPositiveIterationCount) {
    // crypto::pbkdf2 is noexcept and forwards `iterations` straight to
    // PKCS5_PBKDF2_HMAC_SHA1, which fails for iterations <= 0. On that failure the
    // implementation must clear the key buffer and return an *empty* string rather than
    // expose the uninitialised buffer as key material. A positive key_size is used so the
    // earlier `key_size <= 0` guard does NOT short-circuit — the PKCS5 failure itself is
    // what we are exercising.
    EXPECT_NO_THROW({
        EXPECT_TRUE(qb::crypto::pbkdf2("password", "salt", 0, 16).empty());
        EXPECT_TRUE(qb::crypto::pbkdf2("password", "salt", -1, 16).empty());
        EXPECT_TRUE(qb::crypto::pbkdf2("password", "salt", -4096, 32).empty());
    });

    // A single positive iteration with the same positive key_size succeeds — this proves the
    // emptiness above is caused by the iteration count, not by the key_size or inputs.
    EXPECT_EQ(qb::crypto::pbkdf2("password", "salt", 1, 16).size(), 16u);
}

// =============================================================================
// generate_secure_random_string — rejection-sampling refill loop
// =============================================================================

TEST(CryptoReachableEdgesTest, SecureRandomStringOutputPropertiesUnderBiasedRange) {
    // Exercise production entropy with a biased range. Pool exhaustion is not an
    // oracle here: a legitimate initial draw can satisfy the entire request.
    const std::string range  = make_range(129);
    const std::size_t length = 5000;
    const std::string result = qb::crypto::generate_secure_random_string(length, range);

    // Length contract holds regardless of how many bytes were rejected/refilled.
    ASSERT_EQ(result.size(), length);

    // Every emitted character must come from the supplied range (rejection sampling must not
    // leak an out-of-range byte, e.g. one of the discarded 129..255 values).
    const std::set<char> allowed(range.begin(), range.end());
    for (const char c : result) {
        EXPECT_TRUE(allowed.count(c) == 1) << "emitted character outside the supplied range";
    }

    // The output must not be degenerate: a long draw over a 129-symbol alphabet should use a
    // large fraction of the alphabet. A stuck/biased generator (or a refill that re-seeds to a
    // constant) would collapse this count.
    const std::set<char> used(result.begin(), result.end());
    EXPECT_GT(used.size(), range.size() / 2);

    // Two independent long draws over the biased range must differ.
    EXPECT_NE(result, qb::crypto::generate_secure_random_string(length, range));
}

TEST(CryptoReachableEdgesTest, SecureRandomStringStaysInRangeForOddAlphabet) {
    // A small odd range (size 3: 256 % 3 != 0) also enters the rejection loop but is unlikely
    // to exhaust the pool at this length — this pins the in-range/length contract for the
    // common short-token case that still passes through the rejection comparison.
    const std::string range  = make_range(3);
    const std::string result = qb::crypto::generate_secure_random_string(256, range);

    ASSERT_EQ(result.size(), 256u);
    const std::set<char> allowed(range.begin(), range.end());
    for (const char c : result) {
        EXPECT_TRUE(allowed.count(c) == 1);
    }
    // All three symbols should appear across 256 draws over a 3-symbol alphabet.
    const std::set<char> used(result.begin(), result.end());
    EXPECT_EQ(used.size(), range.size());
}

// =============================================================================
// evp — chunked streaming digest loop over a > buffer_size input
// =============================================================================

TEST(CryptoReachableEdgesTest, StreamDigestMatchesOneShotForLargeMultiChunkInput) {
    // crypto::evp reads the stream in 128 KiB chunks; a 300 KiB input forces several
    // EVP_DigestUpdate iterations (the read `while` loop), whereas every existing stream test
    // uses a 20-byte string that runs the loop once. The chunked digest must byte-for-byte
    // equal the one-shot string digest of the same data for each algorithm — a chunk-boundary
    // bug (dropped/duplicated bytes, wrong gcount handling) would diverge here.
    std::string data(300u * 1024u, '\0');
    for (std::size_t i = 0; i < data.size(); ++i) {
        data[i] = static_cast<char>('A' + static_cast<int>(i % 26));
    }
    ASSERT_GT(data.size(), 131072u); // strictly larger than crypto's internal buffer_size

    {
        std::istringstream stream(data);
        EXPECT_EQ(qb::crypto::md5(stream), qb::crypto::md5(data));
    }
    {
        std::istringstream stream(data);
        EXPECT_EQ(qb::crypto::sha1(stream), qb::crypto::sha1(data));
    }
    {
        std::istringstream stream(data);
        EXPECT_EQ(qb::crypto::sha256(stream), qb::crypto::sha256(data));
    }
    {
        std::istringstream stream(data);
        EXPECT_EQ(qb::crypto::sha512(stream), qb::crypto::sha512(data));
    }
}

TEST(CryptoReachableEdgesTest, IteratedStreamDigestMatchesOneShotForLargeInput) {
    // The iterated stream overloads first run the multi-chunk evp() loop, then fold the digest
    // `iterations - 1` more times. Exercise that combination on a multi-chunk input and pin it
    // against the iterated string overload (which folds the same way over the one-shot digest).
    std::string data(200u * 1024u, '\0');
    for (std::size_t i = 0; i < data.size(); ++i) {
        data[i] = static_cast<char>(static_cast<unsigned char>((i * 31u + 7u) & 0xFFu));
    }
    ASSERT_GT(data.size(), 131072u);

    {
        std::istringstream stream(data);
        EXPECT_EQ(qb::crypto::sha256(stream, 3), qb::crypto::sha256(data, 3));
    }
    {
        std::istringstream stream(data);
        EXPECT_EQ(qb::crypto::sha512(stream, 5), qb::crypto::sha512(data, 5));
    }
}

// =============================================================================
// The thread's OpenSSL error queue: what an operation names, and what it leaves
// =============================================================================

/// OpenSSL's text for an error code, as an exception names it after its "Failed to ...: " (0: no error).
std::string
openssl_text(unsigned long code) {
    char text[256];
    ERR_error_string_n(code, text, sizeof(text));
    return std::string(text);
}

/// The thread's queue read whole, its oldest entry first, every entry taken off it.
std::vector<unsigned long>
take_the_queue() {
    std::vector<unsigned long> queue;
    for (unsigned long code = ERR_get_error(); code != 0; code = ERR_get_error())
        queue.push_back(code);
    return queue;
}

/// Entries raised by hand as a TLS call that failed on the thread leaves them for the application to read, under the
/// application's own: the application's entry and a mark it set on it, then the SSL library's reason for the failed
/// call and a mark on that one too -- so that what an operation queues after them can be popped, and what was found
/// read back. Returns that reason, the queue's newest entry.
unsigned long
leave_entries_as_a_failed_tls_call_leaves() {
    ERR_clear_error();
    ERR_raise_data(ERR_LIB_USER, 41, "planted: the application's own");
    EXPECT_EQ(ERR_set_mark(), 1);
    ERR_raise(ERR_LIB_SSL, SSL_R_WRONG_VERSION_NUMBER);
    EXPECT_EQ(ERR_set_mark(), 1);
    return ERR_peek_last_error();
}

/// What leave_entries_as_a_failed_tls_call_leaves() left is in the queue, whole, under whatever was queued after it:
/// popping to the newer mark reads the SSL library's entry back, popping to the older one the application's, each mark
/// where it was set. Empties the queue.
void
expect_the_entries_found(unsigned long found) {
    EXPECT_EQ(ERR_pop_to_mark(), 1) << "the mark on the failed call's entry is gone from the queue";
    EXPECT_EQ(ERR_peek_last_error(), found) << "the failed call's entry is gone from the queue";
    EXPECT_EQ(ERR_pop_to_mark(), 1) << "the application's mark is gone from the queue";
    const auto left = take_the_queue();
    ASSERT_EQ(left.size(), 1u) << "the queue under the application's mark is not the one it set the mark on";
    EXPECT_EQ(ERR_GET_LIB(left.front()), ERR_LIB_USER);
    EXPECT_EQ(ERR_GET_REASON(left.front()), 41);
}

/// What `operation` threw, "" when it threw nothing.
std::string
thrown_by(std::function<void()> const &operation) {
    try {
        operation();
    } catch (std::runtime_error const &e) {
        return std::string(e.what());
    }
    return std::string();
}

// A hot primitive of qb::crypto (crypto_modern.cpp: the symmetric ciphers, hash(), hmac(), generate_random_bytes())
// that OpenSSL fails names the newest entry of the thread's queue -- the reason it queued itself, the text it names
// from an empty queue, when it queued one, as the decrypt does -- and takes nothing off the queue: the entries and the
// marks it found stay, under what it queued, which stays too. It named the queue's FIRST entry, whoever queued it, and
// took that entry off the queue -- here the application's own, its mark with it (Huly QB-1284). A call that queues
// nothing is named by the newest entry another call left: what a reading made on the failure alone cannot tell.
TEST(CryptoOpensslErrorQueue, AHotPrimitiveFailureNamesTheNewestEntryAndTakesNothingOffTheQueue) {
    using crypto   = qb::crypto;
    const auto cbc = crypto::SymmetricAlgorithm::AES_256_CBC;
    // A CBC final whose padding is bad.
    const std::vector<unsigned char> key(32, 0x11), iv(16, 0x22), garbage(32, 0x55), data{'q', 'b'};
    const auto                       decrypt = [&] {
        static_cast<void>(crypto::decrypt(garbage, key, iv, cbc));
    };
    ERR_clear_error();
    const std::string   own    = thrown_by(decrypt);
    const unsigned long queued = ERR_peek_last_error(); // its own newest entry
    ERR_clear_error();
    ASSERT_FALSE(own.empty()) << "the decrypt did not fail: the case proves nothing";
    ASSERT_EQ(own.find(openssl_text(0)), std::string::npos) << "the decrypt named no OpenSSL reason: the case proves nothing";
    EXPECT_NE(queued, 0ul) << "the decrypt took its own entry off the queue";
    const unsigned long found = leave_entries_as_a_failed_tls_call_leaves();
    const std::string   after = thrown_by(decrypt);
    std::cout << "[  QUEUE   ] decrypt(), AES-256-CBC: from an empty queue \"" << own << "\"; after entries planted as a failed TLS "
              << "call leaves them \"" << after << "\"\n";
    EXPECT_EQ(after, own) << "the decrypt named an entry it did not queue";
    EXPECT_EQ(ERR_peek_last_error(), queued) << "the queue's newest entry is not the decrypt's own: " << openssl_text(ERR_peek_last_error());
    expect_the_entries_found(found);
    // A hot primitive that succeeds takes nothing off the queue either.
    const unsigned long kept = leave_entries_as_a_failed_tls_call_leaves();
    EXPECT_EQ(crypto::decrypt(crypto::encrypt(data, key, iv, cbc), key, iv, cbc), data);
    EXPECT_EQ(crypto::generate_random_bytes(32).size(), 32u);
    EXPECT_EQ(ERR_peek_last_error(), kept) << "a primitive that succeeded left " << openssl_text(ERR_peek_last_error());
    expect_the_entries_found(kept);
}

// A key operation of qb::crypto (crypto_asymmetric.cpp: PEM conversion, key pairs, Ed25519, X25519, RSA and EC
// signatures) opens qb::detail::openssl_error_scope in each member that names OpenSSL's reason: a failure names the
// newest entry its own call queued, whatever another call left in the thread's queue, and every call -- failed,
// refused or done -- removes what it queued and leaves what it found, marks included. Each named the queue's FIRST
// entry, whoever queued it, and took it off the queue -- here the application's own, its mark with it --, its own
// entries left behind (Huly QB-1284). The rows reach each member whose scope is the only one around the OpenSSL call
// that queues: a refused RSA signature (digest_verify_pem(): "invalid padding"; an EC one, "provider signature
// failure", on 3.5.7 and 3.6.3, nothing on 3.0.2), a refused Ed25519 one in PEM form (ed25519_verify_with(): "provider
// signature failure" on 3.5.7 and 3.6.3, nothing on 3.0.2), an X25519 exchange with a low-order peer in PEM form
// (derive_shared_secret(): "failed during derivation").
TEST(CryptoOpensslErrorQueue, AKeyOperationNamesItsOwnReasonAndLeavesTheQueueAsItFoundIt) {
    using crypto = qb::crypto;
    // Half an Ed25519 key, half an X25519 key, a PEM that does not parse, an X25519 public key of order 1 (all zero).
    const std::vector<unsigned char> short_key(16, 0x33), zero_key(32, 0), data{'q', 'b'};
    const std::string                not_a_pem  = "-----BEGIN PRIVATE KEY-----\nnot base64\n";
    const std::string                low_order  = "-----BEGIN PUBLIC KEY-----\nMCowBQYDK2VuAyEAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=\n"
                                                  "-----END PUBLIC KEY-----\n";
    const auto                       ed         = crypto::generate_ed25519_keypair_bytes(); // private, public
    const auto                       ed_pem     = crypto::generate_ed25519_keypair();
    const auto                       x          = crypto::generate_x25519_keypair_bytes();
    const auto                       x_pem      = crypto::generate_x25519_keypair();
    const auto                       rsa        = crypto::generate_rsa_keypair(2048);
    const auto                       ec         = crypto::generate_ec_keypair("prime256v1");
    std::vector<unsigned char>       forged     = crypto::ed25519_sign(data, ed.first);
    std::vector<unsigned char>       forged_pem = crypto::ed25519_sign(data, ed_pem.first);
    std::vector<unsigned char>       rsa_forged = crypto::rsa_sign(data, rsa.first);
    std::vector<unsigned char>       ec_forged  = crypto::ec_sign(data, ec.first);
    forged[0] ^= 0x01;
    forged_pem[0] ^= 0x01;
    rsa_forged[0] ^= 0x01;
    ec_forged[ec_forged.size() / 2] ^= 0x01;
    const std::pair<const char *, std::function<void()>> failures[] = {
        {"rsa_sign(), a PEM that does not parse", [&] { static_cast<void>(crypto::rsa_sign(data, not_a_pem)); }},
        {"ed25519_sign(), a raw key of 16 octets", [&] { static_cast<void>(crypto::ed25519_sign(data, short_key)); }},
        {"ed25519_verify(), a raw public key of 16 octets", [&] { static_cast<void>(crypto::ed25519_verify(data, forged, short_key)); }},
        {"x25519_key_exchange(), a raw key of 16 octets", [&] { static_cast<void>(crypto::x25519_key_exchange(short_key, short_key)); }},
        {"x25519_key_exchange(), PEM, a low-order peer", [&] { static_cast<void>(crypto::x25519_key_exchange(x_pem.first, low_order)); }},
        {"x25519_key_exchange(), raw, a low-order peer", [&] { static_cast<void>(crypto::x25519_key_exchange(x.first, zero_key)); }},
    };
    for (auto const &row : failures) {
        SCOPED_TRACE(row.first);
        ERR_clear_error();
        const std::string own = thrown_by(row.second);
        ASSERT_FALSE(own.empty()) << "the operation did not fail: the case proves nothing";
        ASSERT_EQ(own.find(openssl_text(0)), std::string::npos) << "the operation named no OpenSSL reason: the case proves nothing";
        EXPECT_EQ(ERR_peek_error(), 0ul) << "the failure left what it queued: " << openssl_text(ERR_peek_error());
        const unsigned long found = leave_entries_as_a_failed_tls_call_leaves();
        const std::string   after = thrown_by(row.second);
        std::cout << "[  QUEUE   ] " << row.first << ": from an empty queue \"" << own << "\"; after entries planted as a failed TLS call "
                  << "leaves them \"" << after << "\"\n";
        EXPECT_EQ(after, own) << "the operation named an entry it did not queue";
        EXPECT_EQ(ERR_peek_last_error(), found) << "the queue's newest entry is not the one found: " << openssl_text(ERR_peek_last_error());
        expect_the_entries_found(found);
    }
    // Calls that do not throw: forged signatures refused, and a key pair, a signature and its check that succeed. The
    // Ed25519 check in raw form holds its own scope around ed25519_verify_with()'s: that row shows the call leaves
    // nothing; the PEM form, where ed25519_verify_with()'s scope is alone, shows that scope removes what was queued.
    const std::pair<const char *, std::function<void()>> others[] = {
        {"rsa_verify(), a forged signature", [&] { EXPECT_FALSE(crypto::rsa_verify(data, rsa_forged, rsa.second)); }},
        {"ec_verify(), a forged signature", [&] { EXPECT_FALSE(crypto::ec_verify(data, ec_forged, ec.second)); }},
        {"ed25519_verify(), PEM, a forged signature", [&] { EXPECT_FALSE(crypto::ed25519_verify(data, forged_pem, ed_pem.second)); }},
        {"ed25519_verify(), raw, a forged signature", [&] { EXPECT_FALSE(crypto::ed25519_verify(data, forged, ed.second)); }},
        {"a key pair, a signature, its check", [&] {
             const auto [priv, pub] = crypto::generate_ed25519_keypair_bytes();
             EXPECT_TRUE(crypto::ed25519_verify(data, crypto::ed25519_sign(data, priv), pub));
         }},
    };
    for (auto const &row : others) {
        SCOPED_TRACE(row.first);
        ERR_clear_error();
        row.second();
        const unsigned long left = ERR_peek_error();
        std::cout << "[  QUEUE   ] " << row.first << ": from an empty queue it left " << (left != 0 ? openssl_text(left) : "nothing") << '\n';
        EXPECT_EQ(left, 0ul) << "the call left what it queued: " << openssl_text(left);
        const unsigned long found = leave_entries_as_a_failed_tls_call_leaves();
        row.second();
        EXPECT_EQ(ERR_peek_last_error(), found) << "the queue's newest entry is not the one found: " << openssl_text(ERR_peek_last_error());
        expect_the_entries_found(found);
    }
}

// The scope a call opens first (qb::detail::openssl_error_scope, crypto.h; qb::crypto's key operations open it)
// names the newest entry queued since it began -- never the entry it found, not even one of the same code -- and
// removes what was queued since, leaving the entries and the marks it found; scopes nest.
TEST(CryptoOpensslErrorQueue, AScopeNamesOnlyWhatWasQueuedSinceItBeganAndRemovesIt) {
    const unsigned long found = leave_entries_as_a_failed_tls_call_leaves();
    const std::string   none  = openssl_text(0);
    {
        const qb::detail::openssl_error_scope outer;
        EXPECT_EQ(outer.reason(), none) << "nothing was queued since the scope began";
        {
            const qb::detail::openssl_error_scope inner;
            EXPECT_EQ(inner.reason(), none) << "nothing was queued since the inner scope began";
            ERR_raise(ERR_LIB_EVP, EVP_R_BAD_DECRYPT);
            EXPECT_EQ(inner.reason(), openssl_text(ERR_PACK(ERR_LIB_EVP, 0, EVP_R_BAD_DECRYPT)));
            EXPECT_EQ(outer.reason(), openssl_text(ERR_PACK(ERR_LIB_EVP, 0, EVP_R_BAD_DECRYPT)));
        }
        EXPECT_EQ(ERR_peek_last_error(), found) << "the inner scope left what was queued within it";
        EXPECT_EQ(outer.reason(), none);
        ERR_raise(ERR_LIB_SSL, SSL_R_WRONG_VERSION_NUMBER); // the code of the entry the scope found, queued since
        EXPECT_EQ(outer.reason(), openssl_text(found)) << "an entry of the same code, queued since, is the call's own";
        ERR_raise(ERR_LIB_EVP, EVP_R_DECODE_ERROR);
        EXPECT_EQ(outer.reason(), openssl_text(ERR_PACK(ERR_LIB_EVP, 0, EVP_R_DECODE_ERROR))) << "the newest is named";
    }
    EXPECT_EQ(ERR_peek_last_error(), found) << "the scope left what was queued within it";
    expect_the_entries_found(found);
    {
        const qb::detail::openssl_error_scope errors; // from an empty queue
        EXPECT_EQ(errors.reason(), none);
        ERR_raise(ERR_LIB_EVP, EVP_R_BAD_DECRYPT);
        EXPECT_EQ(errors.reason(), openssl_text(ERR_PACK(ERR_LIB_EVP, 0, EVP_R_BAD_DECRYPT)));
    }
    EXPECT_EQ(ERR_peek_error(), 0ul) << "the scope left what was queued within it";
}

} // namespace
