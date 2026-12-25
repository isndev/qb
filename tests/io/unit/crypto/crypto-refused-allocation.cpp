/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/crypto/crypto-refused-allocation.cpp
 * @brief `qb::crypto` with an allocation refused -- one of OpenSSL's, or one of the program's -- at each place in turn
 *        (Huly QB-1284).
 *
 *   - a signature is a real one or an exception. With an allocation of its DER encoder refused, libcrypto's ECDSA
 *     answers success with a length of 0 when it is asked the length, and of 4294967295 when it signs: `ec_sign()`
 *     returned no octet, that many, or 72 that verify nothing;
 *   - a password is judged or the call throws: `verify_password()` answered false for the right one when Argon2, or the
 *     PBKDF2 a build without it falls back to, had no memory left to judge it;
 *   - a call OpenSSL refuses for want of memory leaves nothing in the thread's OpenSSL error queue, like any refusal;
 *   - an allocation of the program's refused while a failure's text is built leaves neither an entry nor a mark: the
 *     queue is emptied before the text is built;
 *   - the functions that return a string throw when there is no memory for it: declared `noexcept`, they ended the process;
 *   - a hashed password is whole, or there is none;
 *   - no memory to judge a token is no verdict on it.
 *
 * OpenSSL's allocator is replaced before OpenSSL allocates, and the global allocation functions are the shared
 * replacement (tests/shared/qb_test_global_allocation.h). Argon2 calls std::malloc() itself: the system refuses it the
 * memory, under a limit on the process (Linux, Windows).
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup Tests
 */

#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <iterator>
#include <new>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <openssl/crypto.h>
#include <openssl/err.h>

#include <qb/io/crypto.h>
#include <qb/io/crypto_jwt.h>

#include "qb_test_global_allocation.h"

// The process can be held to the memory it has: not under a sanitizer, whose allocator ends the process it cannot serve,
// and not on macOS, which holds a process to no such limit.
#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(hwaddress_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define QB_TEST_UNDER_AN_ALLOCATOR_THAT_ENDS_THE_PROCESS 1
#endif
#endif
#if !defined(QB_TEST_UNDER_AN_ALLOCATOR_THAT_ENDS_THE_PROCESS) && (defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__))
#define QB_TEST_UNDER_AN_ALLOCATOR_THAT_ENDS_THE_PROCESS 1
#endif
#if defined(QB_HAS_ARGON2) && !defined(QB_TEST_UNDER_AN_ALLOCATOR_THAT_ENDS_THE_PROCESS) && (defined(__linux__) || defined(_WIN32))
#define QB_TEST_ARGON2_CAN_BE_REFUSED_MEMORY 1
#if defined(_WIN32)
#include <windows.h>

#include <psapi.h>
#else
#include <fstream>
#include <pthread.h>
#include <sys/resource.h>
#include <unistd.h>
#endif
#endif

namespace crypto_refused_allocation_test {

/// A countdown to the allocation that is refused, alone or with every one after it; -1: none is.
struct countdown {
    long left     = -1;
    bool refused  = false;
    bool for_good = false;

    bool
    grants() noexcept {
        if (left < 0)
            return true;
        if (left != 0) {
            --left;
            return true;
        }
        if (!for_good)
            left = -1;
        refused = true;
        return false;
    }
    void
    arm(long const after, bool const and_every_one_after_it = false) noexcept {
        left     = after;
        refused  = false;
        for_good = and_every_one_after_it;
    }
    void
    disarm() noexcept {
        left = -1;
    }
};

countdown of_openssl; ///< libcrypto's allocations
countdown of_program; ///< the global allocation functions'

/// The largest block asked of the global allocation functions since this was last set to 0.
std::size_t largest_asked = 0;

// As OpenSSL's own allocator answers: nothing for 0 octets, which is no refusal and is not counted.
void *
openssl_malloc(std::size_t size, const char *, int) {
    return size != 0 && of_openssl.grants() ? std::malloc(size) : nullptr;
}

void *
openssl_realloc(void *block, std::size_t size, const char *, int) {
    if (size == 0) {
        std::free(block);
        return nullptr;
    }
    return of_openssl.grants() ? std::realloc(block, size) : nullptr;
}

void
openssl_free(void *block, const char *, int) {
    std::free(block);
}

/// 1 when OpenSSL took the allocator: asked before main(), before anything allocates through OpenSSL.
const int allocator_taken = CRYPTO_set_mem_functions(openssl_malloc, openssl_realloc, openssl_free);

} // namespace crypto_refused_allocation_test

bool
qb::test::global_allocation::admit(std::size_t size) noexcept {
    if (size > crypto_refused_allocation_test::largest_asked)
        crypto_refused_allocation_test::largest_asked = size;
    return crypto_refused_allocation_test::of_program.grants();
}

namespace crypto_refused_allocation_test {

using crypto = qb::crypto;
using bytes  = std::vector<unsigned char>;

std::string
openssl_text(unsigned long code) {
    char text[256];
    ERR_error_string_n(code, text, sizeof(text));
    return std::string(text);
}

/// Calls `digest()`, a call that returns a digest, with the string it returns built where the test can read past it: 64
/// octets of a known value follow the object. An iteration made on an empty digest writes a whole digest where the empty
/// string starts -- 64 octets for SHA-512, past the end of the object under every standard library -- and it writes it
/// inside libcrypto, which no sanitizer instruments: the octets after the string are what tells it. Returns how many of
/// them were written; with none, `read` is given the digest. A string written past is neither read nor destroyed: its
/// own fields may have been written too.
template <typename Digest, typename Read>
std::size_t
written_past_the_digest(Digest &&digest, Read &&read) {
    alignas(std::string) unsigned char room[sizeof(std::string) + 64];
    std::memset(room, 0xA5, sizeof(room));
    std::string *const made    = new (room) std::string(digest());
    std::size_t        written = 0;
    for (std::size_t i = sizeof(std::string); i < sizeof(room); ++i)
        written += room[i] != 0xA5 ? 1 : 0;
    if (written != 0)
        return written;
    read(*made);
    made->~basic_string();
    return 0;
}

/// The program's own entries, as it leaves them: one under its mark, one above.
void
plant_the_programs_entries() {
    ERR_clear_error();
    ERR_raise(ERR_LIB_USER, 41);
    ASSERT_EQ(ERR_set_mark(), 1);
    ERR_raise(ERR_LIB_USER, 42);
}

/// Whether the queue is what plant_the_programs_entries() left, whole, its mark where it was. Empties it.
bool
the_programs_entries_are_there() {
    const bool there = ERR_GET_REASON(ERR_peek_last_error()) == 42 && ERR_GET_LIB(ERR_peek_last_error()) == ERR_LIB_USER
                       && ERR_pop_to_mark() == 1 && ERR_GET_REASON(ERR_get_error()) == 41 && ERR_peek_error() == 0;
    ERR_clear_error();
    return there;
}

// libcrypto's ECDSA answers success when an allocation of its DER encoder is refused: with a length of 0 at the call that
// asks the length, of 4294967295 at the one that signs (3.0.2, 3.5.7, 3.6.3, 4.0.3). Each allocation OpenSSL makes for a
// signature is refused in turn, alone and with every one after it -- memory that ran out and did not come back: given no
// room, the call that signs asks the length again, and its second 0 was a signature of no octet. What ec_sign() returns
// verifies, or it throws. The same sweep for RSA and for Ed25519.
TEST(CryptoRefusedAllocation, ASignatureIsARealOneOrAnException) {
    ASSERT_EQ(allocator_taken, 1) << "OpenSSL refused the allocator: the case proves nothing";
    const bytes data(64, 7);
    const auto  ec = crypto::generate_ec_keypair(), rsa = crypto::generate_rsa_keypair(2048), ed = crypto::generate_ed25519_keypair();
    struct row {
        const char                        *name;
        std::function<bytes()>             sign;
        std::function<bool(bytes const &)> verifies;
        std::size_t                        most; ///< the longest signature of that key
    };
    const row rows[] = {
        {"ec_sign(), P-256", [&] { return crypto::ec_sign(data, ec.first); },
         [&](bytes const &s) { return crypto::ec_verify(data, s, ec.second); }, 72},
        {"rsa_sign(), 2048 bits", [&] { return crypto::rsa_sign(data, rsa.first); },
         [&](bytes const &s) { return crypto::rsa_verify(data, s, rsa.second); }, 256},
        {"ed25519_sign(), PEM", [&] { return crypto::ed25519_sign(data, ed.first); },
         [&](bytes const &s) { return crypto::ed25519_verify(data, s, ed.second); }, 64},
        // ed25519_sign() signs with the key its PEM holds: handed an EC key it makes an ECDSA signature, by the same two
        // calls of OpenSSL, whose answers need the same two checks.
        {"ed25519_sign(), the PEM of an EC key", [&] { return crypto::ed25519_sign(data, ec.first); },
         [&](bytes const &s) { return crypto::ec_verify(data, s, ec.second); }, 72},
    };
    for (int half = 0; half < 2 * static_cast<int>(std::size(rows)); ++half) {
        const row  &r        = rows[half / 2];
        const bool  for_good = half % 2 != 0;
        const char *how      = for_good ? ", with every one after it" : "";
        SCOPED_TRACE(std::string(r.name) + how);
        ASSERT_TRUE(r.verifies(r.sign())) << "the signature does not verify with every allocation granted";
        long places = 0, thrown = 0, wrong = 0;
        for (long n = 0;; ++n) {
            bytes signature;
            bool  threw = false;
            ERR_clear_error();
            largest_asked = 0;
            of_openssl.arm(n, for_good);
            try {
                signature = r.sign();
            } catch (std::exception const &) {
                threw = true;
            }
            of_openssl.disarm();
            const unsigned long left = ERR_peek_error();
            // The length OpenSSL answers when it signs is the size the signature is then given: 4294967295 octets asked of
            // the program, were it taken as answered.
            EXPECT_LE(largest_asked, std::size_t{1} << 16)
                << "allocation " << n << ": the signature asked the program for one block of " << largest_asked << " octets";
            if (!of_openssl.refused) {
                ASSERT_FALSE(threw) << "the signature failed with every allocation granted";
                break; // every allocation of a signature was refused once
            }
            ++places;
            if (threw) {
                ++thrown;
                EXPECT_EQ(left, 0ul) << "allocation " << n << ": the refused signature left " << openssl_text(left);
            } else if (signature.size() > r.most || !r.verifies(signature)) {
                ++wrong;
                ADD_FAILURE() << "allocation " << n << " refused: " << signature.size()
                              << " octets returned as a signature, which verify nothing";
            }
            ERR_clear_error();
            ASSERT_LT(n, 100000) << "the sweep does not end";
        }
        std::cout << "[  ALLOC   ] " << r.name << ": " << places << " allocations refused in turn" << how << ", " << thrown
                  << " signatures refused, " << wrong << " wrong\n";
        EXPECT_GT(thrown, 0) << "no refused allocation refused a signature: the case proves nothing";
    }
}

/// What verify_password() answers: "true", "false", or what it threw.
std::string
judged(const std::string &password, const std::string &hash) {
    try {
        return crypto::verify_password(password, hash) ? "true" : "false";
    } catch (std::exception const &e) {
        return e.what();
    }
}

#if defined(QB_TEST_ARGON2_CAN_BE_REFUSED_MEMORY)
/// While it lives, the process is given no more than `room` octets of memory beyond those it holds.
class no_more_memory_than {
public:
#if defined(_WIN32)
    explicit no_more_memory_than(std::size_t const room) {
        PROCESS_MEMORY_COUNTERS_EX now{};
        now.cb = sizeof(now);
        held   = _job != nullptr && GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&now), sizeof(now))
                 && AssignProcessToJobObject(_job, GetCurrentProcess()) && limit(now.PrivateUsage + room);
    }
    ~no_more_memory_than() {
        limit(0);
        CloseHandle(_job);
    }
#else
    explicit no_more_memory_than(std::size_t const room) {
        rlim_t        pages = 0;
        std::ifstream statm("/proc/self/statm");
        rlimit        now{};
        if (!(statm >> pages) || getrlimit(RLIMIT_AS, &_before) != 0)
            return;
        now          = _before;
        now.rlim_cur = pages * static_cast<rlim_t>(sysconf(_SC_PAGESIZE)) + room;
        held         = setrlimit(RLIMIT_AS, &now) == 0;
    }
    ~no_more_memory_than() {
        if (held)
            setrlimit(RLIMIT_AS, &_before);
    }
#endif
    no_more_memory_than(no_more_memory_than const &)            = delete;
    no_more_memory_than &operator=(no_more_memory_than const &) = delete;

    bool held = false; ///< whether the system took the limit

private:
#if defined(_WIN32)
    bool
    limit(std::size_t const most) noexcept {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = most != 0 ? JOB_OBJECT_LIMIT_PROCESS_MEMORY : 0;
        info.ProcessMemoryLimit               = most;
        return SetInformationJobObject(_job, JobObjectExtendedLimitInformation, &info, sizeof(info)) != 0;
    }
    HANDLE _job = CreateJobObjectW(nullptr, nullptr); // the process stays in it, unlimited, once it is closed
#else
    rlimit _before{};
#endif
};

// Argon2 takes 64 MiB to judge a password hash_password() hashed. Refused them it judged nothing, and the answer was
// false: the right password was a wrong one while the host was short of memory (3.3.0 too).
TEST(CryptoRefusedAllocation, ARightPasswordIsNoWrongOneForWantOfMemory) {
    const std::string password = "test_password", hash = crypto::hash_password(password);
    std::string       right, wrong, no_hash;
    bool              held = false, no_room = false;
    {
        no_more_memory_than const limit(32u << 20);
        held                       = limit.held;
        void *volatile const block = std::malloc(64u << 20); // volatile: the pair is not optimized away
        no_room                    = block == nullptr;
        std::free(block);
        right   = judged(password, hash);
        wrong   = judged("wrong_password", hash);
        no_hash = judged(password, "invalid_hash_format");
        EXPECT_THROW((void) crypto::hash_password(password), std::runtime_error);
    }
    ASSERT_TRUE(held && no_room) << "the process was given 64 MiB under its limit: the case proves nothing";
    EXPECT_EQ(right, "Password verification failed: Memory allocation error");
    EXPECT_EQ(wrong, "Password verification failed: Memory allocation error");
    EXPECT_EQ(no_hash, "false"); // told without the 64 MiB
    EXPECT_EQ(judged(password, hash), "true");
    EXPECT_EQ(judged("wrong_password", hash), "false");
}

#if defined(__linux__)
// A hash may ask for lanes, each filled by a thread of Argon2's. Refused one it judged nothing either. The threads are
// given a stack the limit has no room for, larger than any the C library kept from an earlier thread.
TEST(CryptoRefusedAllocation, ARightPasswordIsNoWrongOneForWantOfAThread) {
    const std::string password = "test_password";
    // argon2_hash(1 pass, 32 KiB, 4 lanes, that password, the salt "sixteen octets!!", 32 octets)
    const std::string hash = "$argon2id$v=19$m=32,t=1,p=4$c2l4dGVlbiBvY3RldHMhIQ$NVBHKE9RDxvD6QRZTREVbf7iIWl16VTS62uOSQa1lZc";
    pthread_attr_t    before, large;
    ASSERT_EQ(pthread_getattr_default_np(&before), 0);
    ASSERT_EQ(pthread_attr_init(&large), 0);
    ASSERT_EQ(pthread_attr_setstacksize(&large, 64u << 20), 0);
    std::string right;
    bool        held = false;
    ASSERT_EQ(pthread_setattr_default_np(&large), 0);
    {
        no_more_memory_than const limit(1u << 20);
        held  = limit.held;
        right = judged(password, hash);
    }
    EXPECT_EQ(pthread_setattr_default_np(&before), 0);
    pthread_attr_destroy(&large);
    pthread_attr_destroy(&before);
    ASSERT_TRUE(held);
    EXPECT_EQ(right, "Password verification failed: Threading failure");
    EXPECT_EQ(judged(password, hash), "true");
    EXPECT_EQ(judged("wrong_password", hash), "false");
}
#endif
#endif

#if !defined(QB_HAS_ARGON2)
// A build without Argon2 hashes with OpenSSL's PBKDF2. Each allocation OpenSSL makes to judge the right password is
// refused in turn, alone and with every one after it, then each the program makes: it is judged right, or the call
// throws. What the hash's own text gets wrong stays an answer: false.
TEST(CryptoRefusedAllocation, ARightPasswordIsNoWrongOneForWantOfMemory) {
    ASSERT_EQ(allocator_taken, 1) << "OpenSSL refused the allocator: the case proves nothing";
    const std::string password = "test_password", made = crypto::hash_password(password);
    // The same of one iteration, the sweep judging it hundreds of times. A salt of 16 octets, as hash_password() draws it.
    const std::string salt(16, '\7');
    const auto        key = crypto::derive_key(password, {salt.begin(), salt.end()}, 32, crypto::KdfAlgorithm::PBKDF2, 1);
    const std::string derived(key.begin(), key.end());
    const std::string s = crypto::base64::encode(salt), h = crypto::base64::encode(derived), hash = "$pbkdf2-sha256$i=1$" + s + "$" + h;
    ASSERT_EQ(judged(password, made), "true");
    ASSERT_EQ(judged(password, hash), "true");
    for (int mode = 0; mode < 3; ++mode) {
        if (mode == 2 && !qb::test::global_allocation::replaced)
            break;
        countdown &refuser = mode == 2 ? of_program : of_openssl;
        SCOPED_TRACE(mode == 0 ? "one of OpenSSL's" : mode == 1 ? "one of OpenSSL's and every one after it" : "one of the program's");
        long places = 0, thrown = 0;
        for (long n = 0;; ++n) {
            bool right = false, threw = false;
            ERR_clear_error();
            refuser.arm(n, mode == 1);
            try {
                right = crypto::verify_password(password, hash);
            } catch (std::exception const &) {
                threw = true;
            }
            refuser.disarm();
            const unsigned long left = ERR_peek_error();
            if (!refuser.refused) {
                ASSERT_TRUE(right);
                break;
            }
            ++places;
            thrown += threw ? 1 : 0;
            EXPECT_TRUE(right || threw) << "allocation " << n << ": the right password is a wrong one";
            if (threw) {
                EXPECT_EQ(left, 0ul) << "allocation " << n << ": the refused call left " << openssl_text(left);
            }
            ASSERT_LT(n, 100000) << "the sweep does not end";
        }
        std::cout << "[  ALLOC   ] verify_password(): " << places << " allocations refused in turn, " << thrown << " exceptions\n";
        EXPECT_GT(thrown, 0) << "no refused allocation refused the call: the case proves nothing";
    }
    for (const std::string &text :
         {"$pbkdf2-sha256$i=0$" + s + "$" + h, "$pbkdf2-sha256$i=-1$" + s + "$" + h, "$pbkdf2-sha256$i=1$" + s + "$",
          "$pbkdf2-sha256$i=1$" + s.substr(1) + "$" + h, "$pbkdf2-sha256$i=1$" + s + "$" + h.substr(1), "$pbkdf2-sha256$i=1$" + s + "$====",
          "$pbkdf2-sha256$i=1$" + s + "$ab=c" + h, "$pbkdf2-sha256$i=1$" + s + "$" + std::string(44, '!'), std::string("invalid_hash_format")})
        EXPECT_EQ(judged(password, text), "false") << text;
}
#endif

// A call OpenSSL refuses because it was refused memory is a refusal like another: it throws, or answers by value, and
// nothing is left in the queue -- the entries the program had left included. Each allocation of each call is refused
// in turn.
TEST(CryptoRefusedAllocation, ACallOpenSslRefusesForWantOfMemoryLeavesNothing) {
    ASSERT_EQ(allocator_taken, 1) << "OpenSSL refused the allocator: the case proves nothing";
    const bytes            key(32, 1), iv(16, 2), nonce(12, 2), data(64, 7);
    const bytes            cbc                = crypto::encrypt(data, key, iv, crypto::SymmetricAlgorithm::AES_256_CBC);
    const bytes            gcm                = crypto::encrypt(data, key, nonce, crypto::SymmetricAlgorithm::AES_256_GCM);
    const auto             rsa                = crypto::generate_rsa_keypair(2048);
    const auto             x                  = crypto::generate_x25519_keypair_bytes();
    const bytes            rsa_signed         = crypto::rsa_sign(data, rsa.first);
    const std::string      sha256_of_qb       = crypto::sha256("qb"); // refused, the call answers a hash that is not this one
    const std::string      sha512_of_qb_twice = crypto::sha512("qb", 2);
    const std::string      md5_of_qb_twice    = crypto::md5("qb", 2);
    const std::string      qb_in_base64       = crypto::base64::encode("qb");
    const auto             ec                 = crypto::generate_ec_keypair();
    qb::jwt::CreateOptions es_create;
    es_create.algorithm = qb::jwt::Algorithm::ES256;
    es_create.key       = ec.first;
    qb::jwt::VerifyOptions es_verify;
    es_verify.algorithm        = qb::jwt::Algorithm::ES256;
    es_verify.key              = ec.second;
    const std::string es_token = qb::jwt::create({{"a", "b"}}, es_create);
    // The check of the token's ECDSA signature, as jwt::verify() makes it last: the same key, a signature of the same
    // form over the same octets. Its allocations are the last ones of a verification.
    const std::string es_signed_part = es_token.substr(0, es_token.rfind('.'));
    const bytes       es_signed(es_signed_part.begin(), es_signed_part.end());
    const bytes       es_der = crypto::ec_sign(es_signed, ec.first);
    // Each answers true when the call was served, false when it was refused by value; a refusal may also throw.
    // `check` (rows that end with a signature's check): that check alone. A check OpenSSL answers below 0 -- it could
    // not read the signature, or it was refused an allocation on the way -- leaves the queue alone, the program's
    // entries where they were under OpenSSL's own (crypto.h); before the check begins, a refusal empties the queue.
    struct row {
        const char           *first;
        std::function<bool()> second;
        std::function<void()> check = {}; ///< empty: the row ends with no such check
    };
    const row rows[] = {
        {"decrypt(), CBC", [&] { return crypto::decrypt(cbc, key, iv, crypto::SymmetricAlgorithm::AES_256_CBC) == data; }},
        {"decrypt(), GCM", [&] { return crypto::decrypt(gcm, key, nonce, crypto::SymmetricAlgorithm::AES_256_GCM) == data; }},
        {"encrypt(), GCM", [&] { return !crypto::encrypt(data, key, nonce, crypto::SymmetricAlgorithm::AES_256_GCM).empty(); }},
        {"hash(), SHA-256", [&] { return crypto::hash(data, crypto::DigestAlgorithm::SHA256).size() == 32; }},
        {"hmac(), SHA-256", [&] { return crypto::hmac(data, key, crypto::DigestAlgorithm::SHA256).size() == 32; }},
        {"hmac_sha256()", [&] { return crypto::hmac_sha256(key, "qb").size() == 32; }},
        {"pbkdf2()", [&] { return !crypto::pbkdf2("password", "salt", 2, 20).empty(); }},
        {"sha256(), a string", [&] { return crypto::sha256("qb") == sha256_of_qb; }},
        // Two iterations: a stream digest OpenSSL refused is empty, and an iteration made on it wrote 64 octets where the
        // empty string starts, past the end of its object.
        {"sha512(), a stream, 2 iterations",
         [&] {
             std::istringstream stream("qb");
             bool               sound   = false;
             const std::size_t  written = written_past_the_digest([&] { return crypto::sha512(stream, 2); },
                                                                  [&](const std::string &made) { sound = made == sha512_of_qb_twice; });
             EXPECT_EQ(written, 0u) << "octets written past the end of the digest's string";
             return sound;
         }},
        // md5()'s stream form iterates with OpenSSL's one-shot, which is served when the stream's own digest was refused:
        // the empty string that digest left is not iterated, and stays an empty string -- a whole digest was written where
        // it starts, its terminator with it.
        {"md5(), a stream, 2 iterations",
         [&] {
             std::istringstream stream("qb");
             const std::string  made = crypto::md5(stream, 2);
             EXPECT_TRUE(!made.empty() || made.c_str()[0] == '\0') << "an empty digest was written over";
             return made == md5_of_qb_twice;
         }},
        {"base64_decode()", [&] { return crypto::base64_decode("cWI=").size() == 2; }},
        {"rsa_verify()", [&] { return crypto::rsa_verify(data, rsa_signed, rsa.second); }},
        {"x25519_key_exchange(), raw", [&] { return crypto::x25519_key_exchange(x.first, x.second).size() == 32; }},
        // The string form of base64, a key pair made and written as PEM, and the two conversions of an ECDSA signature
        // between DER and the token's raw form: each has a refusal of its own that empties the queue.
        {"base64::decode()", [&] { return crypto::base64::decode(qb_in_base64) == "qb"; }},
        {"generate_ec_keypair()", [&] { return !crypto::generate_ec_keypair().first.empty(); }},
        {"jwt::create(), ES256", [&] { return !qb::jwt::create({{"a", "b"}}, es_create).empty(); }},
        {"jwt::verify(), ES256", [&] { return qb::jwt::verify(es_token, es_verify).is_valid(); },
         [&] { static_cast<void>(crypto::ec_verify(es_signed, es_der, ec.second)); }},
    };
    for (auto const &row : rows) {
        SCOPED_TRACE(row.first);
        // How many allocations the row's last check makes, with every one granted.
        long in_the_check = 0;
        if (row.check) {
            of_openssl.arm(1000000);
            row.check();
            in_the_check = 1000000 - of_openssl.left;
            of_openssl.disarm();
            ASSERT_GT(in_the_check, 0);
        }
        std::vector<long> left_alone; // the places of the refusals that left the queue alone
        long              places = 0, refusals = 0, served_with_an_entry = 0;
        for (long n = 0;; ++n) {
            ASSERT_NO_FATAL_FAILURE(plant_the_programs_entries());
            bool served = false;
            of_openssl.arm(n);
            try {
                served = row.second();
            } catch (std::exception const &) {
                served = false;
            }
            of_openssl.disarm();
            if (!of_openssl.refused) {
                EXPECT_TRUE(served) << "the call failed with every allocation granted";
                EXPECT_TRUE(the_programs_entries_are_there()) << "a call that was served changed the queue";
                break; // every allocation of the call was refused once
            }
            ++places;
            if (!served) {
                ++refusals;
                const unsigned long left = ERR_peek_error();
                if (left != 0 && row.check) {
                    // Left alone: the program's two entries first, then OpenSSL's own.
                    EXPECT_EQ(ERR_GET_REASON(ERR_get_error()), 41) << "allocation " << n;
                    EXPECT_EQ(ERR_GET_REASON(ERR_get_error()), 42) << "allocation " << n;
                    EXPECT_NE(ERR_GET_LIB(ERR_peek_error()), ERR_LIB_USER) << "allocation " << n;
                    left_alone.push_back(n);
                } else {
                    EXPECT_EQ(left, 0ul) << "allocation " << n << ": the refused call left " << openssl_text(left);
                }
            } else if (!the_programs_entries_are_there()) {
                ++served_with_an_entry; // OpenSSL went on without the block it was refused, and said so in the queue
            }
            ERR_clear_error();
            ASSERT_LT(n, 100000) << "the sweep does not end";
        }
        std::cout << "[  ALLOC   ] " << row.first << ": " << places << " allocations refused in turn, " << refusals << " refusals, "
                  << served_with_an_entry << " served with an entry of OpenSSL's left\n";
        EXPECT_GT(refusals, 0) << "no refused allocation refused the call: the row proves nothing";
        if (row.check) {
            std::cout << "[  ALLOC   ] " << row.first << ": its last " << in_the_check << " allocations are the signature's check; "
                      << left_alone.size() << " refusals left the queue alone\n";
            for (const long n : left_alone)
                EXPECT_GE(n, places - in_the_check) << "allocation " << n << " of " << places
                                                    << ": refused before the signature's check began, with OpenSSL's entry left in the queue";
        }
    }
}

#if QB_TEST_REPLACES_GLOBAL_ALLOCATION && !(defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL != 0)
// An exception's text is built after OpenSSL refused the call. An allocation of the program's refused there -- the
// text, the exception's copy of it -- throws std::bad_alloc in the text's place: the queue is already empty, and no
// mark of the call's is left on the program's entries. One refused before OpenSSL was asked leaves the queue as the
// program had it. Each allocation the program makes in the call is refused in turn. Compiled where a program can
// replace the global allocation functions, and not under MSVC's Debug standard library, whose noexcept string members
// allocate.
TEST(CryptoRefusedAllocation, AFailureWhoseTextCannotBeBuiltLeavesNeitherEntryNorMark) {
    const bytes                                          key(32, 0x11), iv(16, 0x22), garbage(32, 0x55), data{'q', 'b'};
    const std::string                                    not_a_pem = "-----BEGIN PRIVATE KEY-----\nnot base64\n";
    const std::pair<const char *, std::function<void()>> rows[]    = {
        {"decrypt(), CBC, a padding that is wrong",
         [&] { static_cast<void>(crypto::decrypt(garbage, key, iv, crypto::SymmetricAlgorithm::AES_256_CBC)); }},
        {"rsa_sign(), a PEM that does not parse", [&] { static_cast<void>(crypto::rsa_sign(data, not_a_pem)); }},
        {"ed25519_sign(), a raw key of 16 octets", [&] { static_cast<void>(crypto::ed25519_sign(data, bytes(16, 0x33))); }},
    };
    for (auto const &row : rows) {
        SCOPED_TRACE(row.first);
        long places = 0, after_the_refusal = 0;
        for (long n = 0;; ++n) {
            ASSERT_NO_FATAL_FAILURE(plant_the_programs_entries());
            bool no_memory = false, refused_by_openssl = false;
            of_program.arm(n);
            try {
                row.second();
            } catch (std::bad_alloc const &) {
                no_memory = true;
            } catch (std::runtime_error const &) {
                refused_by_openssl = true;
            }
            of_program.disarm();
            const unsigned long left = ERR_peek_error();
            if (!of_program.refused) {
                EXPECT_TRUE(refused_by_openssl) << "the call did not fail: the case proves nothing";
                EXPECT_EQ(left, 0ul) << "the refused call left " << openssl_text(left);
                ERR_clear_error();
                break; // every allocation of the program's in the call was refused once
            }
            ++places;
            ASSERT_TRUE(no_memory || refused_by_openssl) << "allocation " << n << ": the call returned";
            if (left == 0) {
                ++after_the_refusal; // OpenSSL had refused the call: the queue was emptied before the allocation was asked
                EXPECT_EQ(ERR_pop_to_mark(), 0) << "allocation " << n << ": a mark is left in an empty queue";
            } else {
                EXPECT_TRUE(the_programs_entries_are_there())
                    << "allocation " << n << ": the queue holds something else than what the program left: " << openssl_text(left);
            }
            ERR_clear_error();
            ASSERT_LT(n, 100000) << "the sweep does not end";
        }
        std::cout << "[  ALLOC   ] " << row.first << ": " << places << " allocations of the program refused in turn, " << after_the_refusal
                  << " of them after OpenSSL refused the call\n";
        EXPECT_GT(after_the_refusal, 0) << "no allocation was refused after OpenSSL refused the call: the case proves nothing";
    }
}

// Each allocation of the program's, in each function that returns a string, refused in turn: the call throws, the thread's
// queue is as the program left it, and the same call made again is served.
TEST(CryptoRefusedAllocation, AStringThereIsNoMemoryForIsThrownToTheCaller) {
    const std::string  text(100, 'q'), in_base64 = crypto::base64::encode(text), in_hex = crypto::to_hex_string(text);
    std::istringstream stream(text);
    const auto         again = [&stream]() -> std::istream         &{
        stream.clear();
        stream.seekg(0);
        return stream;
    };
    const std::pair<const char *, std::function<std::string()>> rows[] = {
        {"base64::encode()", [&] { return crypto::base64::encode(text); }},
        {"base64::decode()", [&] { return crypto::base64::decode(in_base64); }},
        {"to_hex_string()", [&] { return crypto::to_hex_string(text); }},
        {"hex_to_string()", [&] { return crypto::hex_to_string(in_hex); }},
        {"evp()", [&] { return crypto::evp(again(), EVP_sha256()); }},
        {"md5()", [&] { return crypto::md5(text); }},
        {"md5(), a stream", [&] { return crypto::md5(again()); }},
        {"sha1()", [&] { return crypto::sha1(text); }},
        {"sha1(), a stream", [&] { return crypto::sha1(again()); }},
        {"sha256()", [&] { return crypto::sha256(text, 2); }},
        {"sha256(), a stream", [&] { return crypto::sha256(again(), 2); }},
        {"sha512()", [&] { return crypto::sha512(text); }},
        {"sha512(), a stream", [&] { return crypto::sha512(again()); }},
        {"pbkdf2()", [&] { return crypto::pbkdf2("password", "salt", 2, 40); }},
    };
    long refused = 0;
    for (auto const &row : rows) {
        SCOPED_TRACE(row.first);
        const std::string whole = row.second();
        ASSERT_FALSE(whole.empty());
        for (long n = 0;; ++n) {
            ASSERT_NO_FATAL_FAILURE(plant_the_programs_entries());
            std::string made;
            bool        threw = false;
            of_program.arm(n);
            try {
                made = row.second();
            } catch (std::bad_alloc const &) {
                threw = true;
            }
            of_program.disarm();
            EXPECT_EQ(threw, of_program.refused) << "allocation " << n;
            EXPECT_TRUE(the_programs_entries_are_there()) << "allocation " << n << " changed the queue";
            ERR_clear_error();
            if (!of_program.refused) {
                EXPECT_TRUE(made == whole);
                break; // every allocation of the program's in the call was refused once
            }
            ++refused;
            EXPECT_TRUE(row.second() == whole) << "the call after a refusal, allocation " << n;
            ASSERT_LT(n, 1000) << "the sweep does not end";
        }
    }
    std::cout << "[  ALLOC   ] " << refused << " allocations refused in turn\n";
    EXPECT_GT(refused, 10); // a standard library keeps the shortest digests in the string itself
}

// A hash of a password is the text it is judged by later: one cut short would refuse the right password for good.
TEST(CryptoRefusedAllocation, AHashedPasswordIsWholeOrAnException) {
    const std::string password = "test_password";
    long              thrown   = 0;
    for (long n = 0;; ++n) {
        ASSERT_LT(n, 100) << "the sweep does not end";
        std::string made;
        of_program.arm(n);
        try {
            made = crypto::hash_password(password);
        } catch (std::exception const &) {
            ++thrown;
        }
        of_program.disarm();
        const bool refused = of_program.refused;
        if (!made.empty()) {
            EXPECT_TRUE(crypto::verify_password(password, made)) << "allocation " << n << " refused, the hash made: " << made;
        }
        if (!refused)
            break;
    }
    EXPECT_GE(thrown, 1) << "no refused allocation refused the call: the case proves nothing";
}

// The first allocations of what judges a token, refused in turn: no verdict is given, and the same token is judged after. Those
// that follow are the JSON library's, whose values ask for memory as they are destroyed: refused one there, it ends the process.
TEST(CryptoRefusedAllocation, ATokenThereIsNoMemoryToJudgeIsNotRefused) {
    const std::string                key(32, 'k');
    const std::vector<unsigned char> secret(key.begin(), key.end()), plain(100, 'p');
    qb::jwt::CreateOptions           made;
    made.key = key;
    qb::jwt::VerifyOptions asked;
    asked.key                  = key;
    const std::string jwt      = qb::jwt::create({{"sub", "a subject longer than a string keeps in itself"}}, made);
    const std::string token    = crypto::generate_token(std::string(100, 'p'), secret);
    const std::string envelope = crypto::encrypt_with_metadata(plain, secret, "metadata");

    struct {
        const char           *of;
        long                  first; ///< how many are refused: those before the first JSON value
        std::function<bool()> valid;
    } const rows[] = {
        {"jwt::verify()", 6, [&] { return qb::jwt::verify(jwt, asked).is_valid(); }},
        {"verify_token()", 3, [&] { return crypto::verify_token(token, secret) == std::string(100, 'p'); }},
        {"decrypt_with_metadata()", 1, [&] { return crypto::decrypt_with_metadata(envelope, secret).has_value(); }},
    };
    for (auto const &row : rows) {
        SCOPED_TRACE(row.of);
        for (long n = 0; n < row.first; ++n) {
            SCOPED_TRACE(n);
            of_program.arm(n);
            EXPECT_THROW((void) row.valid(), std::bad_alloc);
            of_program.disarm();
            EXPECT_TRUE(of_program.refused);
            EXPECT_TRUE(row.valid());
        }
    }
}
#endif

} // namespace crypto_refused_allocation_test
