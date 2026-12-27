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
 *   - the thread's OpenSSL error queue around `qb::crypto` (Huly QB-1284). A call that succeeds makes no call into
 *     it: what the application or a failed TLS call left there stays, in order, under its marks. A call OpenSSL refuses
 *     names the queue's OLDEST entry -- its own first from an empty queue, the words 3.3.0 gave -- and leaves the queue
 *     empty, the entries it found included; so does a refusal told by value that OpenSSL queued a reason for. A refusal
 *     it queues nothing for -- an AEAD tag, a signature that is not DER -- leaves the queue as it was. A census holds
 *     that no call that succeeds leaves an entry. `qb::detail::openssl_error_scope`, which a context's configuration
 *     opens, names only what was queued since it began, and removes it.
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

#include <chrono>
#include <cstring>
#include <functional>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <openssl/bio.h>
#include <openssl/core.h>
#include <openssl/core_dispatch.h>
#include <openssl/core_names.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/evperr.h>
#include <openssl/params.h>
#include <openssl/pem.h>
#include <openssl/proverr.h>
#include <openssl/provider.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>
#include <openssl/rsaerr.h>
#include <openssl/sslerr.h>

#include <qb/io/crypto.h>
#include <qb/io/crypto_jwt.h>
#include <qb/utility/build_macros.h>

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

// An iterated digest is the digest of the digest: md5(x, 3) is md5(md5(md5(x))), for the four digests, a string and a
// stream, a short input and one longer than a block. The iterations past the first run on the context that made the
// first, where each was a one-shot call of its own: the bytes are the same.
TEST(CryptoReachableEdgesTest, AnIteratedDigestIsTheDigestOfTheDigest) {
    using crypto                                                       = qb::crypto;
    using digest                                                       = std::string (*)(const std::string &, std::size_t);
    using stream                                                       = std::string (*)(std::istream &, std::size_t);
    const std::pair<const char *, std::pair<digest, stream>> digests[] = {
        {"md5", {&crypto::md5, &crypto::md5}},
        {"sha1", {&crypto::sha1, &crypto::sha1}},
        {"sha256", {&crypto::sha256, &crypto::sha256}},
        {"sha512", {&crypto::sha512, &crypto::sha512}},
    };
    for (const std::string &input : {std::string(), std::string("qb"), make_range(300)}) {
        for (auto const &row : digests) {
            SCOPED_TRACE(std::string(row.first) + ", " + std::to_string(input.size()) + " octets");
            std::string composed = input;
            for (std::size_t iterations = 1; iterations <= 4; ++iterations) {
                composed = row.second.first(composed, 1);
                EXPECT_EQ(row.second.first(input, iterations), composed) << iterations << " iterations, a string";
                std::istringstream in(input);
                EXPECT_EQ(row.second.second(in, iterations), composed) << iterations << " iterations, a stream";
            }
            std::istringstream none(input), again(input);
            EXPECT_EQ(row.second.first(input, 0), row.second.first(input, 1)) << "no iteration is one";
            EXPECT_EQ(row.second.second(none, 0), row.second.second(again, 1)) << "no iteration is one, a stream";
        }
    }
}

/// A digest of the program's own, served by a provider built into a library context of the test. One of its updates is
/// refused the way a provider in its error state refuses one -- an entry queued, 0 answered --, every other call
/// served. Its eight octets say how many updates it was given: '3' eight times after three.
struct refusing_digest {
    std::size_t               updates = 0;
    static inline std::size_t refused = 0; ///< the update refused, counted from 1; 0: none

    static void *
    make(void *) {
        return new (std::nothrow) refusing_digest;
    }
    static void
    drop(void *state) {
        delete static_cast<refusing_digest *>(state);
    }
    static int
    begin(void *state, const OSSL_PARAM[]) {
        static_cast<refusing_digest *>(state)->updates = 0;
        return 1;
    }
    static int
    update(void *state, const unsigned char *, std::size_t) {
        if (++static_cast<refusing_digest *>(state)->updates != refused)
            return 1;
        ERR_raise(ERR_LIB_PROV, ERR_R_OPERATION_FAIL);
        return 0;
    }
    static int
    end(void *state, unsigned char *out, std::size_t *written, std::size_t room) {
        if (room < 8)
            return 0;
        std::memset(out, '0' + static_cast<int>(static_cast<refusing_digest *>(state)->updates), 8);
        *written = 8;
        return 1;
    }
    static int
    constants(OSSL_PARAM params[]) {
        OSSL_PARAM *const block = OSSL_PARAM_locate(params, OSSL_DIGEST_PARAM_BLOCK_SIZE);
        OSSL_PARAM *const size  = OSSL_PARAM_locate(params, OSSL_DIGEST_PARAM_SIZE);
        return (block == nullptr || OSSL_PARAM_set_size_t(block, 64) == 1) && (size == nullptr || OSSL_PARAM_set_size_t(size, 8) == 1);
    }
    static const OSSL_ALGORITHM *
    query(void *, int operation, int *no_store) {
        using entry                            = void (*)(void);
        static const OSSL_DISPATCH functions[] = {
            {OSSL_FUNC_DIGEST_NEWCTX, reinterpret_cast<entry>(&make)},
            {OSSL_FUNC_DIGEST_FREECTX, reinterpret_cast<entry>(&drop)},
            {OSSL_FUNC_DIGEST_INIT, reinterpret_cast<entry>(&begin)},
            {OSSL_FUNC_DIGEST_UPDATE, reinterpret_cast<entry>(&update)},
            {OSSL_FUNC_DIGEST_FINAL, reinterpret_cast<entry>(&end)},
            {OSSL_FUNC_DIGEST_GET_PARAMS, reinterpret_cast<entry>(&constants)},
            {0, nullptr},
        };
        static const OSSL_ALGORITHM digests[] = {
            {"QB-REFUSING", "provider=qb-refusing", functions, nullptr}, {nullptr, nullptr, nullptr, nullptr}
        };
        *no_store = 0;
        return operation == OSSL_OP_DIGEST ? digests : nullptr;
    }
    static int
    provider(const OSSL_CORE_HANDLE *handle, const OSSL_DISPATCH *, const OSSL_DISPATCH **out, void **context) {
        static const OSSL_DISPATCH functions[] = {
            {OSSL_FUNC_PROVIDER_QUERY_OPERATION, reinterpret_cast<void (*)(void)>(&query)},
            {0, nullptr},
        };
        *out     = functions;
        *context = const_cast<OSSL_CORE_HANDLE *>(handle);
        return 1;
    }
};

// evp() digests a stream part by part, with the digest the program gives it. A part OpenSSL refuses to digest -- a
// provider in its error state answers 0 there -- and the parts after it served gave the digest of an input short of
// that part, returned as the stream's: 3.3.0 never read the answer. Each part of a stream refused in turn: the digest
// is the empty string, and nothing of the refusal stays in the thread's queue.
TEST(CryptoReachableEdgesTest, AStreamDigestOnePartOfWhichIsRefusedIsEmpty) {
    OSSL_LIB_CTX *const library = OSSL_LIB_CTX_new();
    ASSERT_NE(library, nullptr);
    ASSERT_EQ(OSSL_PROVIDER_add_builtin(library, "qb-refusing", &refusing_digest::provider), 1);
    OSSL_PROVIDER *const provider = OSSL_PROVIDER_load(library, "qb-refusing");
    ASSERT_NE(provider, nullptr) << "OpenSSL did not load the test's provider: the case proves nothing";
    EVP_MD *const digest = EVP_MD_fetch(library, "QB-REFUSING", nullptr);
    ASSERT_NE(digest, nullptr) << "OpenSSL did not serve the test's digest: the case proves nothing";
    ERR_clear_error();

    const std::string input(1u << 20, 'q'); // several parts: evp() reads 128 KiB at a time
    refusing_digest::refused = 0;
    std::istringstream whole(input);
    const std::string  served = qb::crypto::evp(whole, digest);
    ASSERT_EQ(served.size(), 8u);
    const std::size_t parts = static_cast<std::size_t>(served[0] - '0');
    ASSERT_GE(parts, 3u) << "the stream was digested in fewer than three parts: no part in the middle to refuse";
    EXPECT_EQ(served, std::string(8, served[0]));
    EXPECT_EQ(ERR_peek_error(), 0ul) << "a digest served left an entry";

    for (std::size_t part = 1; part <= parts; ++part) {
        SCOPED_TRACE("part " + std::to_string(part) + " of " + std::to_string(parts) + " refused");
        refusing_digest::refused = part;
        std::istringstream stream(input);
        const std::string  made = qb::crypto::evp(stream, digest);
        EXPECT_TRUE(made.empty()) << "the digest of an input short of one part was returned as the stream's: " << made;
        EXPECT_EQ(ERR_peek_error(), 0ul) << "the refusal left an entry in the thread's queue";
        ERR_clear_error();
    }
    refusing_digest::refused = 0;
    EVP_MD_free(digest);
    EXPECT_EQ(OSSL_PROVIDER_unload(provider), 1);
    OSSL_LIB_CTX_free(library);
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

/// The first entry leave_entries_as_a_failed_tls_call_leaves() plants: the application's own.
const unsigned long the_applications_entry = ERR_PACK(ERR_LIB_USER, 0, 41);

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
    EXPECT_EQ(ERR_peek_last_error(), found) << "the queue's newest entry is not the one found: " << openssl_text(ERR_peek_last_error());
    EXPECT_EQ(ERR_pop_to_mark(), 1) << "the mark on the failed call's entry is gone from the queue";
    EXPECT_EQ(ERR_peek_last_error(), found) << "the failed call's entry is gone from the queue";
    EXPECT_EQ(ERR_pop_to_mark(), 1) << "the application's mark is gone from the queue";
    const auto left = take_the_queue();
    ASSERT_EQ(left.size(), 1u) << "the queue under the application's mark is not the one it set the mark on";
    EXPECT_EQ(left.front(), the_applications_entry);
}

/// What a call of qb::crypto that OpenSSL refused leaves of the thread's queue, whatever the queue held before it
/// (detail::openssl_error_drain::failed(), crypto.h): nothing -- no entry of its own, and none of those it found, which
/// it cannot tell from its own. The ONE place of these cases that says what such a call does to the queue.
void
expect_the_queue_a_refusal_leaves() {
    const unsigned long left = ERR_peek_error();
    EXPECT_EQ(left, 0ul) << "the refused call left " << openssl_text(left);
    ERR_clear_error();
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

/// A row of the cases below: a call OpenSSL refuses with an exception, and the reason 3.3.0 named for it from an empty
/// queue -- the FIRST entry the call queues (0: checked to be an OpenSSL reason only).
struct refusal {
    const char           *name;
    std::function<void()> call;
    std::string           what;  ///< the exception's own words before OpenSSL's
    unsigned long         first; ///< the first entry OpenSSL queues for it
};

/// Each refusal names the queue's first entry -- its own first from an empty queue, 3.3.0's words; the application's
/// when the application left entries there -- and leaves nothing in the queue (Huly QB-1284).
void
expect_each_names_the_oldest_entry_and_leaves_the_queue_empty(std::vector<refusal> const &rows) {
    for (auto const &row : rows) {
        SCOPED_TRACE(row.name);
        ERR_clear_error();
        const std::string own = thrown_by(row.call);
        ASSERT_FALSE(own.empty()) << "the operation did not fail: the case proves nothing";
        ASSERT_EQ(own.find(openssl_text(0)), std::string::npos) << "the operation named no OpenSSL reason: the case proves nothing";
        if (row.first != 0) {
            EXPECT_EQ(own, row.what + openssl_text(row.first)) << "not the words 3.3.0 gave: the first entry the call queued";
        }
        expect_the_queue_a_refusal_leaves();
        static_cast<void>(leave_entries_as_a_failed_tls_call_leaves());
        const std::string after = thrown_by(row.call);
        std::cout << "[  QUEUE   ] " << row.name << ": from an empty queue \"" << own << "\"; after entries planted as a failed TLS call "
                  << "leaves them \"" << after << "\"\n";
        EXPECT_EQ(after, row.what + openssl_text(the_applications_entry)) << "the queue's first entry is the one named, as in 3.3.0";
        expect_the_queue_a_refusal_leaves();
    }
}

/// Every provider's algorithm refused while `call` runs: the default properties ask for a FIPS provider, and none is
/// loaded, so a fetch finds nothing ("unsupported"). Restored when the call returns or throws.
void
with_no_algorithm_served(std::function<void()> const &call) {
    struct restore {
        ~restore() {
            EVP_set_default_properties(nullptr, "");
        }
    } const back;
    ASSERT_EQ(EVP_set_default_properties(nullptr, "fips=yes"), 1);
    call();
}

/// A private RSA key of 512 bits in PEM, which qb::crypto does not generate: too short for a SHA-512 signature.
std::string
rsa_512_bit_key() {
    const qb::detail::openssl_ptr<EVP_PKEY> key{EVP_RSA_gen(512)};
    const qb::detail::openssl_ptr<BIO>      out{BIO_new(BIO_s_mem())};
    if (!key || !out || PEM_write_bio_PrivateKey(out.get(), key.get(), nullptr, nullptr, 0, nullptr, nullptr) != 1)
        return std::string();
    char      *text   = nullptr;
    const long length = BIO_get_mem_data(out.get(), &text);
    ERR_clear_error();
    return std::string(text, static_cast<std::size_t>(length));
}

// A decryption a block cipher refuses -- a padding that is wrong, a last block that is short -- is one exception with
// OpenSSL's words for each, 3.3.0's; it names the queue's first entry and leaves the queue empty. A decryption, an
// encryption and a random draw that succeed leave the queue as they found it: they make no call into it.
TEST(CryptoOpensslErrorQueue, ARefusedDecryptNamesTheQueuesOldestEntryAndLeavesItEmpty) {
    using crypto                         = qb::crypto;
    const auto                       cbc = crypto::SymmetricAlgorithm::AES_256_CBC;
    const std::vector<unsigned char> key(32, 0x11), iv(16, 0x22), garbage(32, 0x55), odd(33, 0x55), data{'q', 'b'};
    expect_each_names_the_oldest_entry_and_leaves_the_queue_empty({
        {"decrypt(), AES-256-CBC, a padding that is wrong", [&] { static_cast<void>(crypto::decrypt(garbage, key, iv, cbc)); },
         "Failed to finalize decryption: ", ERR_PACK(ERR_LIB_PROV, 0, PROV_R_BAD_DECRYPT)},
        {"decrypt(), AES-256-CBC, a last block that is short", [&] { static_cast<void>(crypto::decrypt(odd, key, iv, cbc)); },
         "Failed to finalize decryption: ", ERR_PACK(ERR_LIB_PROV, 0, PROV_R_WRONG_FINAL_BLOCK_LENGTH)},
    });
    const unsigned long kept = leave_entries_as_a_failed_tls_call_leaves();
    EXPECT_EQ(crypto::decrypt(crypto::encrypt(data, key, iv, cbc), key, iv, cbc), data);
    EXPECT_EQ(crypto::generate_random_bytes(32).size(), 32u);
    expect_the_entries_found(kept);
}

// A refusal OpenSSL queues nothing for leaves the thread's queue as it was, with no call into it, as 3.3.0 did: an
// AEAD tag that does not verify -- the peer sends such at will --, the token and the two envelopes built on it, and an
// ECDSA signature that is not DER. Each is answered by value. From an empty queue the queue is empty after; over what a
// program left -- one entry, one entry under a mark, a full ring, the entries of a failed TLS call under two marks --
// every entry and every mark is read back. (OpenSSL 3.5.7, 3.6.3 and 4.0.3 queue nothing for these; a version that
// does turns the first check of its row red, here.)
TEST(CryptoOpensslErrorQueue, ARefusalOpenSslQueuedNothingForLeavesTheQueueAsItWas) {
    using crypto = qb::crypto;
    const std::vector<unsigned char> key(32, 0x11), nonce(12, 0x22), data{'q', 'b'}, not_der(70, 0x41);
    std::string                      forged_token = crypto::generate_token("payload", key, std::chrono::seconds(60));
    std::string                      forged_seal  = crypto::encrypt_with_metadata(data, key, "m");
    const std::string                field        = "\"ciphertext\":\"";
    const auto                       sealed_text  = forged_seal.find(field);
    ASSERT_GT(forged_token.size(), 8u);
    ASSERT_NE(sealed_text, std::string::npos) << forged_seal;
    // One character of each base64 text changed for another of its alphabet: the envelope still parses, its tag no
    // longer verifies.
    forged_token[forged_token.size() - 4]    = forged_token[forged_token.size() - 4] == 'A' ? 'B' : 'A';
    char &sealed_octet                       = forged_seal[sealed_text + field.size() + 2];
    sealed_octet                             = sealed_octet == 'A' ? 'B' : 'A';
    std::vector<unsigned char> forged_gcm    = crypto::encrypt(data, key, nonce, crypto::SymmetricAlgorithm::AES_256_GCM);
    std::vector<unsigned char> forged_chacha = crypto::encrypt(data, key, nonce, crypto::SymmetricAlgorithm::CHACHA20_POLY1305);
    forged_gcm.back() ^= 0x01;
    forged_chacha.back() ^= 0x01;
    const auto x      = crypto::generate_x25519_keypair_bytes(); // private, public
    auto       sealed = crypto::ecies_encrypt(data, x.second);   // the sender's ephemeral public key, the ciphertext
    sealed.second.back() ^= 0x01;
    const auto                                           ec     = crypto::generate_ec_keypair();
    const std::pair<const char *, std::function<void()>> rows[] = {
        {"decrypt(), AES-256-GCM",
         [&] { EXPECT_TRUE(crypto::decrypt(forged_gcm, key, nonce, crypto::SymmetricAlgorithm::AES_256_GCM).empty()); }},
        {"decrypt(), ChaCha20-Poly1305",
         [&] { EXPECT_TRUE(crypto::decrypt(forged_chacha, key, nonce, crypto::SymmetricAlgorithm::CHACHA20_POLY1305).empty()); }},
        {"verify_token()", [&] { EXPECT_EQ(crypto::verify_token(forged_token, key), ""); }},
        {"decrypt_with_metadata()", [&] { EXPECT_FALSE(crypto::decrypt_with_metadata(forged_seal, key).has_value()); }},
        {"ecies_decrypt(), AES-GCM", [&] { EXPECT_TRUE(crypto::ecies_decrypt(sealed.second, sealed.first, x.first).empty()); }},
        {"ec_verify(), a signature that is not DER", [&] { EXPECT_FALSE(crypto::ec_verify(data, not_der, ec.second)); }},
    };
    for (auto const &row : rows) {
        SCOPED_TRACE(row.first);
        ERR_clear_error();
        row.second();
        EXPECT_EQ(ERR_peek_error(), 0ul) << "OpenSSL queued an entry for this refusal: " << openssl_text(ERR_peek_error());
        // One entry of the program's.
        ERR_clear_error();
        ERR_raise(ERR_LIB_USER, 41);
        row.second();
        EXPECT_EQ(take_the_queue(), std::vector<unsigned long>{the_applications_entry}) << "over one entry";
        // One entry under a mark.
        ERR_raise(ERR_LIB_USER, 41);
        ASSERT_EQ(ERR_set_mark(), 1);
        row.second();
        EXPECT_EQ(ERR_peek_last_error(), the_applications_entry) << "over one entry under a mark: an entry stands above it";
        EXPECT_EQ(ERR_pop_to_mark(), 1) << "over one entry under a mark: the mark is gone";
        EXPECT_EQ(take_the_queue(), std::vector<unsigned long>{the_applications_entry}) << "over one entry under a mark";
        // A full ring: sixteen raised, of which OpenSSL keeps the newest fifteen.
        std::vector<unsigned long> ring;
        for (int reason = 101; reason <= 116; ++reason) {
            ERR_raise(ERR_LIB_USER, reason);
            if (reason > 101)
                ring.push_back(ERR_PACK(ERR_LIB_USER, 0, reason));
        }
        row.second();
        // OpenSSL itself queues an entry and takes it back inside some of these calls (a key it parses, a point it
        // decodes): a full ring drops its oldest entry for it. What the ring kept is read back, in order.
        const std::vector<unsigned long> kept_of_ring = take_the_queue();
        ASSERT_LE(kept_of_ring.size(), ring.size());
        EXPECT_GE(kept_of_ring.size() + 2, ring.size()) << "over a full ring: the program's entries were taken";
        EXPECT_EQ(kept_of_ring, std::vector<unsigned long>(ring.end() - static_cast<std::ptrdiff_t>(kept_of_ring.size()), ring.end()))
            << "over a full ring";
        // The entries a failed TLS call leaves, under the program's own, a mark on each.
        const unsigned long kept = leave_entries_as_a_failed_tls_call_leaves();
        row.second();
        expect_the_entries_found(kept);
    }
}

#if OPENSSL_VERSION_NUMBER >= 0x30300000L
// OpenSSL from 4.1 queues one entry for a tag that does not verify, "Provider routines::bad decrypt", where 3.5 and 4.0
// queue none; the tag's site then calls refused_tag(), which takes the queue's newest entry away when it is that one
// and only then. The entry is put there by hand, so that the case runs on every OpenSSL that can take one entry off
// the queue: that entry goes, the program's entry and mark under it stay; an entry of the program's above it, another
// reason of the provider's, the same reason of another library and an empty queue are left as they are. (The site
// itself is run on OpenSSL 4.1.1 by another machine.)
TEST(CryptoOpensslErrorQueue, ARefusedTagsOwnEntryIsTakenAwayAndNoOther) {
    const qb::detail::openssl_error_drain errors;
    const unsigned long                   tags = ERR_PACK(ERR_LIB_PROV, 0, PROV_R_BAD_DECRYPT);
    // The tag's entry above the program's, which is under a mark.
    ERR_clear_error();
    ERR_raise(ERR_LIB_USER, 41);
    ASSERT_EQ(ERR_set_mark(), 1);
    ERR_raise(ERR_LIB_PROV, PROV_R_BAD_DECRYPT);
    errors.refused_tag();
    EXPECT_EQ(ERR_peek_last_error(), the_applications_entry) << "the tag's entry was not taken away";
    EXPECT_EQ(ERR_pop_to_mark(), 1) << "the program's mark is gone";
    EXPECT_EQ(take_the_queue(), std::vector<unsigned long>{the_applications_entry});
    // An entry that says the same and carries the program's mark was there before the call: it stays, with its mark.
    // ERR_count_to_mark() tells it -- every entry of the queue when there is no mark, none above a mark on the newest.
    ERR_raise(ERR_LIB_USER, 41);
    ERR_raise(ERR_LIB_PROV, PROV_R_BAD_DECRYPT);
    EXPECT_EQ(ERR_count_to_mark(), 2) << "with no mark at all the count is not the whole queue";
    ASSERT_EQ(ERR_set_mark(), 1);
    EXPECT_EQ(ERR_count_to_mark(), 0);
    errors.refused_tag();
    EXPECT_EQ(ERR_pop_to_mark(), 1) << "the program's mark went with its entry";
    EXPECT_EQ(take_the_queue(), (std::vector<unsigned long>{the_applications_entry, tags}))
        << "an entry that carries the program's mark was taken";
    // Nothing queued for the tag: the newest entry is the program's.
    ERR_raise(ERR_LIB_PROV, PROV_R_BAD_DECRYPT);
    ERR_raise(ERR_LIB_USER, 41);
    errors.refused_tag();
    EXPECT_EQ(take_the_queue(), (std::vector<unsigned long>{tags, the_applications_entry})) << "an entry of the program's was taken";
    // Another reason of the provider's, the same reason of another library.
    for (const unsigned long other :
         {static_cast<unsigned long>(ERR_PACK(ERR_LIB_PROV, 0, PROV_R_WRONG_FINAL_BLOCK_LENGTH)),
          static_cast<unsigned long>(ERR_PACK(ERR_LIB_EVP, 0, PROV_R_BAD_DECRYPT))}) {
        ERR_raise(ERR_GET_LIB(other), ERR_GET_REASON(other));
        errors.refused_tag();
        EXPECT_EQ(take_the_queue(), std::vector<unsigned long>{other}) << "an entry that is not the tag's was taken: " << openssl_text(other);
    }
    // An empty queue.
    errors.refused_tag();
    EXPECT_EQ(ERR_peek_error(), 0ul);
}
#endif

// The tag's site. A build against OpenSSL 4 looks at the queue's newest entry after a refused tag -- it may run on a
// 4.1 library, which queues one --; a build against OpenSSL 3, whose library never queues it, makes no call into the
// queue. Whether the library this runs on queues that entry is asked of OpenSSL itself, with no call of qb's. Then a
// refused tag over an entry of the program's and, above it, one that says the very same as OpenSSL's: where the
// library queues its own, that one goes and the program's two stay; where a build against OpenSSL 4 runs on a library
// that queues none, the look takes the program's identical entry -- nothing tells it from OpenSSL's --; a build against
// OpenSSL 3 leaves both.
TEST(CryptoOpensslErrorQueue, ARefusedTagLooksAtTheNewestEntryInABuildAgainstOpenSsl4AndNowhereElse) {
    const unsigned long tags                   = ERR_PACK(ERR_LIB_PROV, 0, PROV_R_BAD_DECRYPT);
    bool                the_library_queues_one = false;
    {
        const unsigned char   key[32] = {}, nonce[12] = {}, tag[16] = {};
        unsigned char         out[16];
        int                   length  = 0;
        EVP_CIPHER_CTX *const context = EVP_CIPHER_CTX_new();
        ASSERT_NE(context, nullptr);
        ASSERT_EQ(EVP_DecryptInit_ex(context, EVP_aes_256_gcm(), nullptr, key, nonce), 1);
        ASSERT_EQ(EVP_CIPHER_CTX_ctrl(context, EVP_CTRL_AEAD_SET_TAG, 16, const_cast<unsigned char *>(tag)), 1);
        ERR_clear_error();
        ASSERT_NE(EVP_DecryptFinal_ex(context, out, &length), 1) << "a tag of zeros verified";
        the_library_queues_one = ERR_peek_error() != 0;
        if (the_library_queues_one) {
            EXPECT_EQ(ERR_GET_LIB(ERR_peek_last_error()), ERR_LIB_PROV) << openssl_text(ERR_peek_last_error());
            EXPECT_EQ(ERR_GET_REASON(ERR_peek_last_error()), PROV_R_BAD_DECRYPT) << openssl_text(ERR_peek_last_error());
        }
        ERR_clear_error();
        EVP_CIPHER_CTX_free(context);
    }
    std::cout << "[  TAG     ] " << OpenSSL_version(OPENSSL_VERSION) << ", built against " << OPENSSL_VERSION_TEXT << ": the library queues "
              << (the_library_queues_one ? "one entry" : "nothing") << " for a tag that does not verify\n";
#if OPENSSL_VERSION_NUMBER < 0x40000000L
    EXPECT_FALSE(the_library_queues_one) << "an OpenSSL 3 queues an entry for a refused tag: the tag's site makes no look in this build";
#endif
    const std::vector<unsigned char> key(32, 0x11), nonce(12, 0x22), data{'q', 'b'};
    for (const auto algorithm : {qb::crypto::SymmetricAlgorithm::AES_256_GCM, qb::crypto::SymmetricAlgorithm::CHACHA20_POLY1305}) {
        SCOPED_TRACE(algorithm == qb::crypto::SymmetricAlgorithm::AES_256_GCM ? "AES-256-GCM" : "ChaCha20-Poly1305");
        std::vector<unsigned char> forged = qb::crypto::encrypt(data, key, nonce, algorithm);
        forged.back() ^= 0x01;
        // The program's mark on its identical entry: an entry that carries a mark was there before the call, and stays
        // with its mark, in every build and on every library -- the program's own ERR_pop_to_mark() finds it.
        ERR_clear_error();
        ERR_raise(ERR_LIB_USER, 41);
        ERR_raise(ERR_LIB_PROV, PROV_R_BAD_DECRYPT);
        ASSERT_EQ(ERR_set_mark(), 1);
        EXPECT_TRUE(qb::crypto::decrypt(forged, key, nonce, algorithm).empty());
        EXPECT_EQ(ERR_pop_to_mark(), 1) << "the refused tag took the program's mark";
        EXPECT_EQ(take_the_queue(), (std::vector<unsigned long>{the_applications_entry, tags}))
            << "the refused tag took an entry that carried the program's mark, or left OpenSSL's";
        // The same two entries with no mark.
        ERR_clear_error();
        ERR_raise(ERR_LIB_USER, 41);
        ERR_raise(ERR_LIB_PROV, PROV_R_BAD_DECRYPT);
        EXPECT_TRUE(qb::crypto::decrypt(forged, key, nonce, algorithm).empty());
#if OPENSSL_VERSION_NUMBER >= 0x40000000L
        if (!the_library_queues_one) {
            EXPECT_EQ(take_the_queue(), std::vector<unsigned long>{the_applications_entry})
                << "the refused tag made no look at the queue's newest entry";
            continue;
        }
#endif
        EXPECT_EQ(take_the_queue(), (std::vector<unsigned long>{the_applications_entry, tags}))
            << "the refused tag left OpenSSL's entry, or took one of the program's";
    }
}

// generate_secure_random_string() draws its octets through secure_random_fill(), and OpenSSL's generator may refuse a draw.
// No allocation is involved, so no sweep of refused allocations reaches it: a generator that refuses, and says why in
// the queue, is installed for one call. The call throws, and the queue is empty -- the generator's entry and the
// program's gone, as for every refusal that has a reason. Then the generator serves again.
DISABLE_WARNING_PUSH
DISABLE_WARNING_DEPRECATED
int
a_draw_refused(unsigned char *, int) {
    ERR_raise(ERR_LIB_RAND, RAND_R_ERROR_RETRIEVING_ENTROPY);
    return 0;
}

TEST(CryptoOpensslErrorQueue, ARefusedRandomDrawLeavesTheQueueEmpty) {
    const RAND_METHOD        refusing = {nullptr, a_draw_refused, nullptr, nullptr, a_draw_refused, nullptr};
    const RAND_METHOD *const before   = RAND_get_rand_method();
    ASSERT_EQ(RAND_set_rand_method(&refusing), 1);
    ERR_clear_error();
    ERR_raise(ERR_LIB_USER, 41);
    std::string said;
    try {
        static_cast<void>(qb::crypto::generate_secure_random_string(16, "0123456789abcdef"));
    } catch (std::runtime_error const &refused) {
        said = refused.what();
    }
    const std::vector<unsigned long> left = take_the_queue();
    ASSERT_EQ(RAND_set_rand_method(before), 1);
    EXPECT_EQ(said, "Failed to generate secure random bytes");
    EXPECT_TRUE(left.empty()) << "the refused draw left " << left.size() << " entries, the first "
                              << openssl_text(left.empty() ? 0 : left.front());
    EXPECT_EQ(qb::crypto::generate_secure_random_string(16, "0123456789abcdef").size(), 16u);
    EXPECT_EQ(ERR_peek_error(), 0ul);
}
DISABLE_WARNING_POP

// A key operation of qb::crypto (crypto_asymmetric.cpp: PEM conversion, key pairs, Ed25519, X25519, RSA and EC
// signatures) is paid for each message as a cipher is: one that OpenSSL refuses names the queue's first entry -- from
// an empty queue the first entry its own call queued, the words 3.3.0 gave, where the call's last entry says less
// ("digest too big for rsa key", not "RSA lib"; a decoder's "unsupported", not the "nested asn1 error" under it) -- and
// leaves the queue empty; a signature that does not verify is told by value and leaves it empty too; a key pair, a
// signature and its check that succeed leave it as they found it (Huly QB-1284).
TEST(CryptoOpensslErrorQueue, AKeyOperationNamesTheQueuesOldestEntryAndLeavesItEmpty) {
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
    const std::string                small_rsa  = rsa_512_bit_key();
    std::string                      broken_der = rsa.first; // one character of the key's first base64 line changed
    std::vector<unsigned char>       forged     = crypto::ed25519_sign(data, ed.first);
    std::vector<unsigned char>       forged_pem = crypto::ed25519_sign(data, ed_pem.first);
    std::vector<unsigned char>       rsa_forged = crypto::rsa_sign(data, rsa.first);
    std::vector<unsigned char>       ec_forged  = crypto::ec_sign(data, ec.first);
    ASSERT_FALSE(small_rsa.empty()) << "this OpenSSL makes no 512-bit RSA key: the row of 3.3.0's words proves nothing";
    ASSERT_GT(broken_der.size(), 60u);
    broken_der[60] = broken_der[60] == 'A' ? 'B' : 'A';
    forged[0] ^= 0x01;
    forged_pem[0] ^= 0x01;
    rsa_forged[0] ^= 0x01;
    ec_forged.back() ^= 0x01; // of its second integer, always: a changed octet of the encoding is refused with no entry queued
    const unsigned long not_decoded = ERR_PACK(ERR_LIB_OSSL_DECODER, 0, ERR_R_UNSUPPORTED);
    expect_each_names_the_oldest_entry_and_leaves_the_queue_empty({
        {"rsa_sign(), SHA-512 with a 512-bit key",
         [&] { static_cast<void>(crypto::rsa_sign(data, small_rsa, crypto::DigestAlgorithm::SHA512)); },
         "RSA signing failed: ", ERR_PACK(ERR_LIB_RSA, 0, RSA_R_DIGEST_TOO_BIG_FOR_RSA_KEY)},
        {"rsa_sign(), a key whose DER is broken", [&] { static_cast<void>(crypto::rsa_sign(data, broken_der)); },
         "Failed to parse PEM key: ", not_decoded},
        {"rsa_sign(), a PEM that does not parse", [&] { static_cast<void>(crypto::rsa_sign(data, not_a_pem)); },
         "Failed to parse PEM key: ", not_decoded},
        {"ec_verify(), a private key given for the public one", [&] { static_cast<void>(crypto::ec_verify(data, ec_forged, ec.first)); },
         "Failed to parse PEM key: ", not_decoded},
        {"ed25519_sign(), PEM, a PEM that does not parse", [&] { static_cast<void>(crypto::ed25519_sign(data, not_a_pem)); },
         "Failed to parse PEM key: ", not_decoded},
        {"ed25519_sign(), a raw key of 16 octets", [&] { static_cast<void>(crypto::ed25519_sign(data, short_key)); },
         "Failed to create key from raw bytes: ", 0},
        {"ed25519_verify(), a raw public key of 16 octets", [&] { static_cast<void>(crypto::ed25519_verify(data, forged, short_key)); },
         "Failed to create key from raw bytes: ", 0},
        {"x25519_key_exchange(), a raw key of 16 octets", [&] { static_cast<void>(crypto::x25519_key_exchange(short_key, short_key)); },
         "Failed to create private key from raw bytes: ", 0},
        {"x25519_key_exchange(), PEM, a low-order peer", [&] { static_cast<void>(crypto::x25519_key_exchange(x_pem.first, low_order)); },
         "Key derivation failed: ", 0},
        {"x25519_key_exchange(), raw, a low-order peer", [&] { static_cast<void>(crypto::x25519_key_exchange(x.first, zero_key)); },
         "Key derivation failed: ", 0},
        // A name OpenSSL knows that is no curve: the parameter is taken, and the key generation itself is refused.
        {"generate_ec_keypair(), a name that is no curve", [&] { static_cast<void>(crypto::generate_ec_keypair("SHA256")); },
         "EC key generation failed: ", 0},
    });
    // Calls that do not throw: forged signatures refused, well formed and wrong -- OpenSSL queues for each (three
    // entries for RSA, one for EC and for Ed25519 on 3.5.7, 3.6.3 and 4.0.3; none for those two on 3.0.2) --, and a key
    // pair, a signature and its check that succeed.
    const std::pair<const char *, std::function<void()>> refused[] = {
        {"rsa_verify(), a forged signature", [&] { EXPECT_FALSE(crypto::rsa_verify(data, rsa_forged, rsa.second)); }},
        {"ec_verify(), a forged signature", [&] { EXPECT_FALSE(crypto::ec_verify(data, ec_forged, ec.second)); }},
        {"ed25519_verify(), PEM, a forged signature", [&] { EXPECT_FALSE(crypto::ed25519_verify(data, forged_pem, ed_pem.second)); }},
        {"ed25519_verify(), raw, a forged signature", [&] { EXPECT_FALSE(crypto::ed25519_verify(data, forged, ed.second)); }},
    };
    for (auto const &row : refused) {
        SCOPED_TRACE(row.first);
        ERR_clear_error();
        row.second();
        expect_the_queue_a_refusal_leaves();
        static_cast<void>(leave_entries_as_a_failed_tls_call_leaves());
        row.second();
        expect_the_queue_a_refusal_leaves();
    }
    const unsigned long kept = leave_entries_as_a_failed_tls_call_leaves();
    const auto [priv, pub]   = crypto::generate_ed25519_keypair_bytes();
    EXPECT_TRUE(crypto::ed25519_verify(data, crypto::ed25519_sign(data, priv), pub));
    EXPECT_TRUE(crypto::rsa_verify(data, crypto::rsa_sign(data, rsa.first), rsa.second));
    EXPECT_TRUE(crypto::ec_verify(data, crypto::ec_sign(data, ec.first), ec.second));
    EXPECT_EQ(crypto::x25519_key_exchange(x.first, x.second).size(), 32u);
    expect_the_entries_found(kept);
}

// The calls that name no reason of OpenSSL's leave nothing of a refusal either, whatever they answer: an exception in
// their own words, an empty key, an empty digest. PBKDF2 refuses a count of 0; every algorithm is refused while the
// default properties ask for a provider that is not loaded. 3.3.0 left each of these entries in the queue, where the
// next SSL_get_error() of a TLS session on the thread read it as that session's failure.
TEST(CryptoOpensslErrorQueue, ARefusalThatNamesNoReasonLeavesNothingEither) {
    using crypto = qb::crypto;
    const std::vector<unsigned char>                     key(32, 0x11), iv(16, 0x22), nonce(12, 0x22), salt(16, 0x33), data{'q', 'b'};
    const auto                                           chacha = crypto::SymmetricAlgorithm::CHACHA20_POLY1305;
    const std::string                                    sealed = crypto::encrypt_with_metadata(data, key, "m");
    const auto                                           ed     = crypto::generate_ed25519_keypair_bytes();
    const std::pair<const char *, std::function<void()>> rows[] = {
        {"pbkdf2(), 0 iterations", [&] { EXPECT_TRUE(crypto::pbkdf2("password", "salt", 0, 20).empty()); }},
        {"derive_key(), PBKDF2, 0 iterations",
         [&] {
             EXPECT_THROW(static_cast<void>(crypto::derive_key("password", salt, 32, crypto::KdfAlgorithm::PBKDF2, 0)), std::runtime_error);
         }},
        {"hash(), no algorithm served",
         [&] {
             with_no_algorithm_served(
                 [&] { EXPECT_THROW(static_cast<void>(crypto::hash(data, crypto::DigestAlgorithm::SHA256)), std::runtime_error); });
         }},
        {"hmac(), no algorithm served",
         [&] {
             with_no_algorithm_served(
                 [&] { EXPECT_THROW(static_cast<void>(crypto::hmac(data, key, crypto::DigestAlgorithm::SHA256)), std::runtime_error); });
         }},
        {"hmac_sha256(), no algorithm served",
         [&] { with_no_algorithm_served([&] { EXPECT_THROW(static_cast<void>(crypto::hmac_sha256(key, "qb")), std::runtime_error); }); }},
        {"hkdf(), no algorithm served",
         [&] { with_no_algorithm_served([&] { EXPECT_THROW(static_cast<void>(crypto::hkdf(key, salt, {}, 32)), std::runtime_error); }); }},
        {"encrypt(), no algorithm served",
         [&] {
             with_no_algorithm_served([&] { EXPECT_THROW(static_cast<void>(crypto::encrypt(data, key, nonce, chacha)), std::runtime_error); });
         }},
        {"decrypt(), no algorithm served",
         [&] {
             with_no_algorithm_served([&] { EXPECT_THROW(static_cast<void>(crypto::decrypt(key, key, nonce, chacha)), std::runtime_error); });
         }},
        {"generate_token(), no algorithm served",
         [&] {
             with_no_algorithm_served(
                 [&] { EXPECT_THROW(static_cast<void>(crypto::generate_token("p", key, std::chrono::seconds(60))), std::exception); });
         }},
        {"decrypt_with_metadata(), no algorithm served",
         [&] { with_no_algorithm_served([&] { EXPECT_FALSE(crypto::decrypt_with_metadata(sealed, key).has_value()); }); }},
        {"pbkdf2(), no algorithm served",
         [&] { with_no_algorithm_served([&] { EXPECT_TRUE(crypto::pbkdf2("password", "salt", 2, 20).empty()); }); }},
        {"sha256(), a vector, no algorithm served",
         [&] { with_no_algorithm_served([&] { EXPECT_THROW(static_cast<void>(crypto::sha256(data)), std::runtime_error); }); }},
        // Refused, a digest of a string is empty, at one iteration and at several: 3.3.0 answered a zero-filled hash, the
        // same for every input. MD5's one-shot is OpenSSL's own code, which no provider refuses. A row for one
        // iteration and a row for several: each has its own way out, and empties the queue itself.
        {"sha1(), sha256(), sha512(), a string, no algorithm served",
         [&] {
             with_no_algorithm_served([&] {
                 EXPECT_TRUE(crypto::sha1("qb").empty());
                 EXPECT_TRUE(crypto::sha256("qb").empty());
                 EXPECT_TRUE(crypto::sha512("qb").empty());
             });
         }},
        {"sha1(), sha256(), sha512(), a string, several iterations, no algorithm served",
         [&] {
             with_no_algorithm_served([&] {
                 EXPECT_TRUE(crypto::sha1("qb", 2).empty());
                 EXPECT_TRUE(crypto::sha256("qb", 3).empty());
                 EXPECT_TRUE(crypto::sha512("qb", 2).empty());
                 EXPECT_EQ(crypto::md5("qb", 2).size(), 16u);
             });
         }},
        {"md5(), sha256(), sha512(), a stream, no algorithm served",
         [&] {
             with_no_algorithm_served([&] {
                 std::istringstream first("qb"), second("qb"), third("qb");
                 EXPECT_TRUE(crypto::md5(first, 2).empty());
                 EXPECT_TRUE(crypto::sha256(second).empty());
                 EXPECT_TRUE(crypto::sha512(third, 3).empty());
             });
         }},
        {"generate_ed25519_keypair(), no algorithm served",
         [&] { with_no_algorithm_served([&] { EXPECT_THROW(static_cast<void>(crypto::generate_ed25519_keypair()), std::runtime_error); }); }},
        {"ed25519_sign(), raw, no algorithm served",
         [&] { with_no_algorithm_served([&] { EXPECT_THROW(static_cast<void>(crypto::ed25519_sign(data, ed.first)), std::runtime_error); }); }},
        {"jwt::create(), HS256, no algorithm served", [&] {
             with_no_algorithm_served([&] {
                 qb::jwt::CreateOptions options;
                 options.algorithm = qb::jwt::Algorithm::HS256;
                 options.key       = "secret";
                 EXPECT_THROW(static_cast<void>(qb::jwt::create({{"a", "b"}}, options)), std::exception);
             });
         }},
    };
    for (auto const &row : rows) {
        SCOPED_TRACE(row.first);
        ERR_clear_error();
        row.second();
        expect_the_queue_a_refusal_leaves();
        static_cast<void>(leave_entries_as_a_failed_tls_call_leaves());
        row.second();
        expect_the_queue_a_refusal_leaves();
    }
}

// The census: no call of qb::crypto or qb::jwt that succeeds leaves an entry in the thread's queue, nor takes one off
// it -- each row from an empty queue and under entries planted as a failed TLS call leaves them. A call that succeeds
// makes no call into the queue, so what holds this is OpenSSL queuing nothing for a call it serves: a version of it
// that queues for one of these turns its row red, here.
TEST(CryptoOpensslErrorQueue, NoCallThatSucceedsLeavesAnEntryOrTakesOne) {
    using crypto = qb::crypto;
    using bytes  = std::vector<unsigned char>;
    const bytes       key(32, 0x11), key16(16, 0x11), iv(16, 0x22), nonce(12, 0x22), salt(16, 0x33), data(64, 'q'), aad{'a'};
    const auto        cbc = crypto::SymmetricAlgorithm::AES_256_CBC, gcm = crypto::SymmetricAlgorithm::AES_256_GCM;
    const auto        chacha = crypto::SymmetricAlgorithm::CHACHA20_POLY1305;
    const auto        rsa = crypto::generate_rsa_keypair(2048), ec = crypto::generate_ec_keypair(), ed = crypto::generate_ed25519_keypair();
    const auto        x = crypto::generate_x25519_keypair(), other_x = crypto::generate_x25519_keypair();
    const auto        ed_raw = crypto::generate_ed25519_keypair_bytes(), x_raw = crypto::generate_x25519_keypair_bytes();
    const bytes       cbc_text = crypto::encrypt(data, key, iv, cbc), gcm_text = crypto::encrypt(data, key, nonce, gcm, aad);
    const bytes       chacha_text = crypto::encrypt(data, key, nonce, chacha);
    const bytes       rsa_signed = crypto::rsa_sign(data, rsa.first), ec_signed = crypto::ec_sign(data, ec.first);
    const bytes       ed_signed = crypto::ed25519_sign(data, ed.first), ed_raw_signed = crypto::ed25519_sign(data, ed_raw.first);
    const std::string token  = crypto::generate_token("payload", key, std::chrono::seconds(60)),
                      sealed = crypto::encrypt_with_metadata(data, key, "m");
    const auto        ecies  = crypto::ecies_encrypt(data, x_raw.second);
    const std::string hashed = crypto::hash_password("password");
    const auto        jwt_of = [&](qb::jwt::Algorithm algorithm, std::string const &sign_key, std::string const &check_key) {
        qb::jwt::CreateOptions create;
        create.algorithm            = algorithm;
        create.key                  = sign_key;
        const std::string      made = qb::jwt::create({{"a", "b"}}, create);
        qb::jwt::VerifyOptions verify;
        verify.algorithm = algorithm;
        verify.key       = check_key;
        EXPECT_TRUE(qb::jwt::verify(made, verify).is_valid()) << made;
    };
    const std::pair<const char *, std::function<void()>> rows[] = {
        {"encrypt(), decrypt(): CBC", [&] { EXPECT_EQ(crypto::decrypt(crypto::encrypt(data, key, iv, cbc), key, iv, cbc), data); }},
        {"encrypt(), decrypt(): GCM with AAD",
         [&] { EXPECT_EQ(crypto::decrypt(crypto::encrypt(data, key, nonce, gcm, aad), key, nonce, gcm, aad), data); }},
        {"encrypt(), decrypt(): ChaCha20-Poly1305",
         [&] { EXPECT_EQ(crypto::decrypt(crypto::encrypt(data, key, nonce, chacha), key, nonce, chacha), data); }},
        {"decrypt(): the three ciphers",
         [&] {
             EXPECT_EQ(crypto::decrypt(cbc_text, key, iv, cbc), data);
             EXPECT_EQ(crypto::decrypt(gcm_text, key, nonce, gcm, aad), data);
             EXPECT_EQ(crypto::decrypt(chacha_text, key, nonce, chacha), data);
         }},
        {"generate_random_bytes(), secure_random_fill(), generate_iv(), generate_key(), generate_salt(), generate_unique_iv()",
         [&] {
             bytes filled(48);
             EXPECT_EQ(crypto::generate_random_bytes(32).size(), 32u);
             EXPECT_TRUE(crypto::secure_random_fill(filled));
             EXPECT_EQ(crypto::generate_iv(gcm).size(), 12u);
             EXPECT_EQ(crypto::generate_key(cbc).size(), 32u);
             EXPECT_EQ(crypto::generate_salt(16).size(), 16u);
             EXPECT_EQ(crypto::generate_unique_iv().size(), 12u);
         }},
        {"generate_secure_random_string()", [&] { EXPECT_EQ(crypto::generate_secure_random_string(24).size(), 24u); }},
        {"hash(): every digest",
         [&] {
             for (const auto digest :
                  {crypto::DigestAlgorithm::MD5, crypto::DigestAlgorithm::SHA1, crypto::DigestAlgorithm::SHA224,
                   crypto::DigestAlgorithm::SHA256, crypto::DigestAlgorithm::SHA384, crypto::DigestAlgorithm::SHA512,
                   crypto::DigestAlgorithm::BLAKE2B512, crypto::DigestAlgorithm::BLAKE2S256})
                 EXPECT_FALSE(crypto::hash(data, digest).empty());
         }},
        {"hmac(), hmac_sha256(), sha256() of a vector",
         [&] {
             EXPECT_EQ(crypto::hmac(data, key, crypto::DigestAlgorithm::SHA256).size(), 32u);
             EXPECT_EQ(crypto::hmac_sha256(key, "qb").size(), 32u);
             EXPECT_EQ(crypto::sha256(data).size(), 32u);
         }},
        {"md5(), sha1(), sha256(), sha512(): a string and a stream",
         [&] {
             std::istringstream a("qb"), b("qb"), c("qb"), d("qb");
             EXPECT_EQ(crypto::md5("qb", 2).size(), 16u);
             EXPECT_EQ(crypto::sha1("qb").size(), 20u);
             EXPECT_EQ(crypto::sha256("qb").size(), 32u);
             EXPECT_EQ(crypto::sha512("qb", 2).size(), 64u);
             EXPECT_EQ(crypto::md5(a).size(), 16u);
             EXPECT_EQ(crypto::sha1(b, 2).size(), 20u);
             EXPECT_EQ(crypto::sha256(c).size(), 32u);
             EXPECT_EQ(crypto::sha512(d).size(), 64u);
         }},
        {"base64 and base64url, both ways",
         [&] {
             EXPECT_EQ(crypto::base64_decode(crypto::base64_encode(data.data(), data.size())), data);
             EXPECT_EQ(crypto::base64url_decode(crypto::base64url_encode(data)), data);
             EXPECT_EQ(crypto::base64::decode(crypto::base64::encode("qb")), "qb");
         }},
        {"pbkdf2(), hkdf(), derive_key(): PBKDF2, HKDF, Argon2",
         [&] {
             EXPECT_EQ(crypto::pbkdf2("password", "salt", 2, 20).size(), 20u);
             EXPECT_EQ(crypto::hkdf(key, key16, {}, 64).size(), 64u);
             EXPECT_EQ(crypto::derive_key("password", salt, 32, crypto::KdfAlgorithm::PBKDF2, 2).size(), 32u);
             EXPECT_EQ(crypto::derive_key("password", salt, 32, crypto::KdfAlgorithm::HKDF).size(), 32u);
             crypto::Argon2Params small;
             small.t_cost      = 1;
             small.m_cost      = 64;
             small.parallelism = 1;
             EXPECT_EQ(crypto::derive_key("password", salt, 32, crypto::KdfAlgorithm::Argon2, 1, small).size(), 32u);
         }},
        {"hash_password(), verify_password()",
         [&] {
             EXPECT_TRUE(crypto::verify_password("password", crypto::hash_password("password")));
             EXPECT_TRUE(crypto::verify_password("password", hashed));
         }},
        {"generate_token(), verify_token()",
         [&] {
             EXPECT_EQ(crypto::verify_token(crypto::generate_token("payload", key, std::chrono::seconds(60)), key), "payload");
             EXPECT_EQ(crypto::verify_token(token, key), "payload");
         }},
        {"encrypt_with_metadata(), decrypt_with_metadata()",
         [&] {
             EXPECT_TRUE(crypto::decrypt_with_metadata(crypto::encrypt_with_metadata(data, key, "m"), key).has_value());
             EXPECT_TRUE(crypto::decrypt_with_metadata(sealed, key).has_value());
         }},
        {"ecies_encrypt(), ecies_decrypt(): AES-GCM, ChaCha20, the standard mode",
         [&] {
             const auto made = crypto::ecies_encrypt(data, x_raw.second);
             EXPECT_EQ(crypto::ecies_decrypt(made.second, made.first, x_raw.first), data);
             EXPECT_EQ(crypto::ecies_decrypt(ecies.second, ecies.first, x_raw.first), data);
             for (const auto mode : {crypto::ECIESMode::CHACHA20, crypto::ECIESMode::STANDARD}) {
                 const auto other = crypto::ecies_encrypt(data, x_raw.second, {}, mode);
                 EXPECT_EQ(crypto::ecies_decrypt(other.second, other.first, x_raw.first, {}, mode), data);
             }
         }},
        {"generate_rsa_keypair(), generate_ec_keypair(), generate_ed25519_keypair(), generate_x25519_keypair(), PEM and raw",
         [&] {
             EXPECT_FALSE(crypto::generate_rsa_keypair(2048).first.empty());
             EXPECT_FALSE(crypto::generate_ec_keypair("secp384r1").first.empty());
             EXPECT_FALSE(crypto::generate_ed25519_keypair().first.empty());
             EXPECT_FALSE(crypto::generate_x25519_keypair().first.empty());
             EXPECT_EQ(crypto::generate_ed25519_keypair_bytes().first.size(), 32u);
             EXPECT_EQ(crypto::generate_x25519_keypair_bytes().first.size(), 32u);
         }},
        {"rsa_sign(), rsa_verify()",
         [&] {
             EXPECT_TRUE(crypto::rsa_verify(data, crypto::rsa_sign(data, rsa.first), rsa.second));
             EXPECT_TRUE(crypto::rsa_verify(data, rsa_signed, rsa.second));
         }},
        {"ec_sign(), ec_verify()",
         [&] {
             EXPECT_TRUE(crypto::ec_verify(data, crypto::ec_sign(data, ec.first), ec.second));
             EXPECT_TRUE(crypto::ec_verify(data, ec_signed, ec.second));
         }},
        {"ed25519_sign(), ed25519_verify(): PEM and raw",
         [&] {
             EXPECT_TRUE(crypto::ed25519_verify(data, crypto::ed25519_sign(data, ed.first), ed.second));
             EXPECT_TRUE(crypto::ed25519_verify(data, ed_signed, ed.second));
             EXPECT_TRUE(crypto::ed25519_verify(data, crypto::ed25519_sign(data, ed_raw.first), ed_raw.second));
             EXPECT_TRUE(crypto::ed25519_verify(data, ed_raw_signed, ed_raw.second));
         }},
        {"x25519_key_exchange(): PEM and raw",
         [&] {
             EXPECT_EQ(crypto::x25519_key_exchange(x.first, other_x.second), crypto::x25519_key_exchange(other_x.first, x.second));
             EXPECT_EQ(crypto::x25519_key_exchange(x_raw.first, x_raw.second).size(), 32u);
         }},
        {"jwt::create(), jwt::create_token(), jwt::verify(): HS256, RS256, ES256, EdDSA", [&] {
             qb::jwt::CreateOptions with_claims;
             with_claims.algorithm = qb::jwt::Algorithm::HS256;
             with_claims.key       = "secret";
             EXPECT_FALSE(qb::jwt::create_token({{"a", "b"}}, "issuer", "subject", "audience", std::chrono::seconds(60),
                                                std::chrono::seconds(0), "id", with_claims)
                              .empty());
             jwt_of(qb::jwt::Algorithm::HS256, "secret", "secret");
             jwt_of(qb::jwt::Algorithm::RS256, rsa.first, rsa.second);
             jwt_of(qb::jwt::Algorithm::ES256, ec.first, ec.second);
             jwt_of(qb::jwt::Algorithm::EdDSA, ed.first, ed.second);
         }},
    };
    for (auto const &row : rows) {
        SCOPED_TRACE(row.first);
        ERR_clear_error();
        row.second();
        const unsigned long left = ERR_peek_error();
        EXPECT_EQ(left, 0ul) << "the call was served and left " << openssl_text(left);
        const unsigned long found = leave_entries_as_a_failed_tls_call_leaves();
        row.second();
        expect_the_entries_found(found);
    }
}

// The scope a call paid once a context opens first (qb::detail::openssl_error_scope, crypto.h: a context's
// configuration) names the newest entry queued since it began -- never the entry it found, not even one of the same
// code -- and removes what was queued since, leaving the entries and the marks it found; scopes nest.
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
    expect_the_entries_found(found);
    {
        const qb::detail::openssl_error_scope errors; // from an empty queue
        EXPECT_EQ(errors.reason(), none);
        ERR_raise(ERR_LIB_EVP, EVP_R_BAD_DECRYPT);
        EXPECT_EQ(errors.reason(), openssl_text(ERR_PACK(ERR_LIB_EVP, 0, EVP_R_BAD_DECRYPT)));
    }
    EXPECT_EQ(ERR_peek_error(), 0ul) << "the scope left what was queued within it";
}

/// The same entry each time: one line of the program raises it, with no text of its own.
void
raise_the_same_entry() {
    ERR_raise(ERR_LIB_SSL, SSL_R_NO_CIPHER_MATCH);
}

// The thread already holds the very entry the call's refusal queues -- the same line of OpenSSL, the same words: the
// application asked OpenSSL the same thing and was refused the same way. What stands above the scope's mark is the
// call's, whatever it says: the scope names it, and its end removes that one and leaves the one found. On a thread of
// its own: a place of OpenSSL's ring that held an entry before keeps a flag of it, by which the two could be told
// apart by chance.
TEST(CryptoOpensslErrorQueue, AScopeNamesAnEntryThatRepeatsTheOneItFound) {
    unsigned long found = 0, before = 1, named = 0, newest_after = 0, mark_after = 0, second_after = 1;
    std::thread([&] {
        raise_the_same_entry();
        found = ERR_peek_last_error();
        static_cast<void>(ERR_set_mark()); // the application's own mark, on the entry it left
        {
            const qb::detail::openssl_error_scope errors;
            before = errors.code();
            raise_the_same_entry();
            named = errors.code();
        }
        newest_after = ERR_peek_last_error();
        mark_after   = static_cast<unsigned long>(ERR_pop_to_mark());
        static_cast<void>(ERR_get_error());
        second_after = ERR_get_error();
    }).join();
    ASSERT_NE(found, 0ul);
    EXPECT_EQ(before, 0ul) << "nothing was queued since the scope began";
    EXPECT_EQ(named, found) << "the entry queued since the scope began repeats the one found, and is the call's own";
    EXPECT_EQ(newest_after, found);
    EXPECT_EQ(mark_after, 1ul) << "the application's mark is gone";
    EXPECT_EQ(second_after, 0ul) << "the scope left the entry queued within it";
}

// A call that empties the queue before it reads (the chain loader Context::identity() calls does) drops the entry the
// scope found, its mark with it; what the call then queues is built where that entry stood, and may say the same. The
// queue is then the call's alone: the scope names its newest entry, and removes it.
TEST(CryptoOpensslErrorQueue, AScopeNamesWhatACallQueuedAfterItEmptiedTheQueue) {
    unsigned long found = 0, named = 0, left = 1;
    std::thread([&] {
        raise_the_same_entry();
        found = ERR_peek_last_error();
        {
            const qb::detail::openssl_error_scope errors;
            ERR_clear_error();
            raise_the_same_entry();
            named = errors.code();
        }
        left = ERR_peek_error();
    }).join();
    ASSERT_NE(found, 0ul);
    EXPECT_EQ(named, found) << "the call's own entry, queued after it emptied the queue, is not named";
    EXPECT_EQ(left, 0ul) << "the scope left the entry queued within it";
}

// The newest entry the scope finds may carry no code -- OpenSSL makes the entry (ERR_new()) before it gives it one. It
// is an entry all the same: the scope's mark goes on it, and its end removes what was queued since, not what it found.
TEST(CryptoOpensslErrorQueue, AScopeKeepsWhatItFoundUnderAnEntryWithNoCode) {
    ERR_clear_error();
    ERR_raise(ERR_LIB_USER, 41);
    ERR_new();
    ASSERT_EQ(ERR_peek_last_error(), 0ul) << "the entry made last carries a code: the case proves nothing";
    {
        const qb::detail::openssl_error_scope errors;
        ERR_raise(ERR_LIB_EVP, EVP_R_BAD_DECRYPT);
        EXPECT_EQ(errors.code(), ERR_PACK(ERR_LIB_EVP, 0, EVP_R_BAD_DECRYPT));
    }
    EXPECT_EQ(ERR_peek_error(), the_applications_entry) << "the scope removed an entry it found";
    ERR_clear_error();
}

} // namespace
