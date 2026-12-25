/**
 * @file qb/io/crypto.h
 * @brief Cryptographic utilities for the QB IO library
 *
 * This file provides cryptographic functionality using the OpenSSL library.
 * It includes support for common cryptographic operations such as hashing
 * (MD5, SHA1, SHA256, SHA512), base64 encoding/decoding, random string
 * generation, and key derivation (PBKDF2).
 *
 * The implementation is encapsulated in the crypto class, which provides
 * both static methods for direct use and nested classes for specific
 * cryptographic operations.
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
 * @ingroup Crypto
 */

#ifndef QB_IO_CRYPTO_H
#define QB_IO_CRYPTO_H

// This header used to `#error "missing OpenSSL Library"` when QB_HAS_SSL was not
// defined. That gated the WHOLE file, including members of `qb::crypto` that are
// plain C++ and call no OpenSSL API -- the hex codec in particular, which the
// PostgreSQL bytea wire format depends on. A cleartext (QB_WITH_SSL=OFF) build of
// qbm-pgsql therefore could not compile at all.
//
// The gate is now per-member: without OpenSSL the class still exists and still
// declares everything that does not need OpenSSL (see crypto_core.cpp for those
// definitions, compiled unconditionally). Everything that does need OpenSSL is
// removed from the class, so using it in a no-SSL build fails at the CALL SITE
// with `no member named 'md5' in 'qb::crypto'` -- pointing at the line that
// actually wants the feature, instead of at this header.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <qb/system/time.h>
#include <istream>
#ifdef QB_HAS_SSL
#include <openssl/aes.h>
#include <openssl/buffer.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/md5.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>
#include <openssl/sha.h>
#endif
#include <cstddef>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <array>

#undef hex_to_string

namespace qb {

#ifdef QB_HAS_SSL
namespace detail {

/**
 * @brief The largest length one call of an OpenSSL function with an `int` length may receive.
 *
 * `EVP_EncryptUpdate`, `EVP_DecryptUpdate`, `RAND_bytes`, `BIO_write`, `BIO_read`, `BIO_new_mem_buf`,
 * `PKCS5_PBKDF2_HMAC` ... take an `int` length while qb's buffers are `size_t`. Handed over unchecked, a
 * length wraps modulo 2^32: 4 GiB + k became k and the call SUCCEEDED on k bytes -- an AEAD ciphertext of
 * a 17-byte prefix with a valid tag, a random buffer left zero past its first bytes (Huly QB-973, QB-344).
 * Every such call in qb goes through for_each_openssl_chunk() or openssl_int_length() below.
 *
 * INT_MAX rounded down to a multiple of 64: a chunk is a whole number of blocks for every block size
 * OpenSSL's ciphers and digests use, so a chunked update never splits a block it would have to buffer.
 */
inline constexpr std::size_t openssl_max_chunk = static_cast<std::size_t>(std::numeric_limits<int>::max()) & ~std::size_t{63};

/**
 * @brief Hands [0, total) to an OpenSSL call that takes an `int` length, one chunk at a time.
 * @param total     The number of bytes to hand over.
 * @param step      Called as `step(std::size_t offset, int length)` for each consecutive chunk, in order;
 *                  returns false to stop (an OpenSSL failure).
 * @param max_chunk The chunk bound, at most openssl_max_chunk (a smaller one exists for the tests).
 * @return true once every byte was handed over (immediately, with no call, when @p total is 0); false
 *         as soon as @p step returned false.
 */
template <typename Step>
constexpr bool
for_each_openssl_chunk(std::size_t total, Step &&step, std::size_t max_chunk = openssl_max_chunk) {
    const std::size_t bound = max_chunk == 0 || max_chunk > openssl_max_chunk ? openssl_max_chunk : max_chunk;
    for (std::size_t offset = 0; offset < total;) {
        const std::size_t length = total - offset < bound ? total - offset : bound;
        if (!step(offset, static_cast<int>(length)))
            return false;
        offset += length;
    }
    return true;
}

/**
 * @brief A length for an OpenSSL call that cannot be split (a key, a salt, a one-shot derivation).
 * @throws std::length_error naming @p what when @p length exceeds INT_MAX -- never a wrapped value.
 */
inline int
openssl_int_length(std::size_t length, const char *what) {
    if (length > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        throw std::length_error(std::string(what) + ": length exceeds INT_MAX, the limit of OpenSSL's int-length API");
    return static_cast<int>(length);
}

/**
 * @brief The deleter of every OpenSSL handle qb owns.
 *
 * Each handle goes into its owner the line it is created, before any allocation that may throw (Huly
 * QB-345: a `std::vector` allocated between a raw `EVP_CIPHER_CTX_new()` and the `try` that freed it
 * leaked the context on `bad_alloc`). One stateless functor overloaded per type: no function-pointer
 * member, and no function address in a constant expression, which an OpenSSL imported from a DLL
 * (`__declspec(dllimport)`) does not allow on MSVC.
 */
struct openssl_free {
    void
    operator()(EVP_CIPHER_CTX *p) const noexcept {
        EVP_CIPHER_CTX_free(p);
    }
    void
    operator()(EVP_MD_CTX *p) const noexcept {
        EVP_MD_CTX_free(p);
    }
    void
    operator()(EVP_PKEY *p) const noexcept {
        EVP_PKEY_free(p);
    }
    void
    operator()(EVP_PKEY_CTX *p) const noexcept {
        EVP_PKEY_CTX_free(p);
    }
    void
    operator()(EVP_MAC *p) const noexcept {
        EVP_MAC_free(p);
    }
    void
    operator()(EVP_MAC_CTX *p) const noexcept {
        EVP_MAC_CTX_free(p);
    }
    void
    operator()(BIO *p) const noexcept {
        BIO_free_all(p);
    } ///< a chain is owned by its head
    void
    operator()(ECDSA_SIG *p) const noexcept {
        ECDSA_SIG_free(p);
    }
    void
    operator()(BIGNUM *p) const noexcept {
        BN_free(p);
    }
    void
    operator()(X509 *p) const noexcept {
        X509_free(p);
    }
    void
    operator()(char *p) const noexcept {
        OPENSSL_free(p);
    } ///< a text OpenSSL allocated
};

/** @brief An owned OpenSSL handle: `openssl_ptr<EVP_PKEY> key{EVP_PKEY_new()};`. */
template <typename T>
using openssl_ptr = std::unique_ptr<T, openssl_free>;

} // namespace detail
#endif // QB_HAS_SSL

#if _MSC_VER == 1700 // MSVS 2012 has no definition for round()
/**
 * @brief Custom implementation of round() function for MSVS 2012
 * @param x The value to round
 * @return The rounded value
 */
inline double
round(double x) noexcept { // Custom definition of round() for positive numbers
    return floor(x + 0.5);
}
#endif

/**
 * @class crypto
 * @brief Provides cryptographic operations and utilities
 *
 * This class serves as a container for cryptographic operations including
 * hashing, encoding, encryption, and random string generation. It provides
 * a collection of static methods that can be called directly.
 */
class crypto {
    /** @brief Size of the buffer used for cryptographic operations */
    const static std::size_t buffer_size = 131072;

public:
    /** @brief Character range for numeric values (0-9) */
    constexpr static const std::string_view range_numeric = "0123456789";

    /** @brief Character range for alphabetic values (A-Z, a-z) */
    constexpr static const std::string_view range_alpha = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                                                          "abcdefghijklmnopqrstuvwxyz";

    /** @brief Character range for lowercase alphabetic values (a-z) */
    constexpr static const std::string_view range_alpha_lower = "abcdefghijklmnopqrstuvwxyz";

    /** @brief Character range for uppercase alphabetic values (A-Z) */
    constexpr static const std::string_view range_alpha_upper = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";

    /** @brief Character range for alphanumeric values (0-9, A-Z, a-z) */
    constexpr static const std::string_view range_alpha_numeric = "0123456789"
                                                                  "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                                                                  "abcdefghijklmnopqrstuvwxyz";

    /** @brief Character range for alphanumeric values and special characters */
    constexpr static const std::string_view range_alpha_numeric_special = "0123456789"
                                                                          " !\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~"
                                                                          "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                                                                          "abcdefghijklmnopqrstuvwxyz";

    /** @brief Character range for uppercase hexadecimal values (0-9, A-F) */
    constexpr static const std::string_view range_hex_upper = "0123456789ABCDEF";

    /** @brief Character range for lowercase hexadecimal values (0-9, a-f) */
    constexpr static const std::string_view range_hex_lower = "0123456789abcdef";

    /**
     * @brief Character range for binary bytes (0-255)
     *
     * Its first character is a NUL, so the view is built with its explicit length: the `const char *`
     * constructor stops at the first NUL and left this alphabet EMPTY (Huly QB-342).
     */
    constexpr static const std::string_view range_byte{
        "\x00\x01\x02\x03\x04\x05\x06\x07\x08\x09\x0A\x0B\x0C\x0D\x0E\x0F"
        "\x10\x11\x12\x13\x14\x15\x16\x17\x18\x19\x1A\x1B\x1C\x1D\x1E\x1F"
        "\x20\x21\x22\x23\x24\x25\x26\x27\x28\x29\x2A\x2B\x2C\x2D\x2E\x2F"
        "\x30\x31\x32\x33\x34\x35\x36\x37\x38\x39\x3A\x3B\x3C\x3D\x3E\x3F"
        "\x40\x41\x42\x43\x44\x45\x46\x47\x48\x49\x4A\x4B\x4C\x4D\x4E\x4F"
        "\x50\x51\x52\x53\x54\x55\x56\x57\x58\x59\x5A\x5B\x5C\x5D\x5E\x5F"
        "\x60\x61\x62\x63\x64\x65\x66\x67\x68\x69\x6A\x6B\x6C\x6D\x6E\x6F"
        "\x70\x71\x72\x73\x74\x75\x76\x77\x78\x79\x7A\x7B\x7C\x7D\x7E\x7F"
        "\x80\x81\x82\x83\x84\x85\x86\x87\x88\x89\x8A\x8B\x8C\x8D\x8E\x8F"
        "\x90\x91\x92\x93\x94\x95\x96\x97\x98\x99\x9A\x9B\x9C\x9D\x9E\x9F"
        "\xA0\xA1\xA2\xA3\xA4\xA5\xA6\xA7\xA8\xA9\xAA\xAB\xAC\xAD\xAE\xAF"
        "\xB0\xB1\xB2\xB3\xB4\xB5\xB6\xB7\xB8\xB9\xBA\xBB\xBC\xBD\xBE\xBF"
        "\xC0\xC1\xC2\xC3\xC4\xC5\xC6\xC7\xC8\xC9\xCA\xCB\xCC\xCD\xCE\xCF"
        "\xD0\xD1\xD2\xD3\xD4\xD5\xD6\xD7\xD8\xD9\xDA\xDB\xDC\xDD\xDE\xDF"
        "\xE0\xE1\xE2\xE3\xE4\xE5\xE6\xE7\xE8\xE9\xEA\xEB\xEC\xED\xEE\xEF"
        "\xF0\xF1\xF2\xF3\xF4\xF5\xF6\xF7\xF8\xF9\xFA\xFB\xFC\xFD\xFE\xFF",
        256
    };

    /** @brief Supported symmetric cipher algorithms */
    enum class SymmetricAlgorithm { AES_128_CBC, AES_192_CBC, AES_256_CBC, AES_128_GCM, AES_192_GCM, AES_256_GCM, CHACHA20_POLY1305 };

    /** @brief Supported digest algorithms */
    enum class DigestAlgorithm { MD5, SHA1, SHA224, SHA256, SHA384, SHA512, BLAKE2B512, BLAKE2S256 };

    /**
     * @brief Create a cryptographically secure random number generator
     *
     * Creates a random number generator of type T (defaulting to mt19937)
     * seeded with a secure random seed sequence.
     *
     * @tparam T The type of random number generator to create (default: std::mt19937)
     * @return A securely seeded random number generator
     */
    template <typename T = std::mt19937>
    static auto
    random_generator() {
        auto constexpr seed_bytes = sizeof(typename T::result_type) * T::state_size;
        auto constexpr seed_len   = seed_bytes / sizeof(std::seed_seq::result_type);
        auto seed                 = std::array<std::seed_seq::result_type, seed_len>();
        auto dev                  = std::random_device();
        std::generate_n(std::begin(seed), seed_len, std::ref(dev));
        auto seed_seq = std::seed_seq(std::begin(seed), std::end(seed));
        return T{seed_seq};
    }

    /**
     * @brief Generate a random string using characters from the specified range
     *
     * Creates a random string of the specified length using only characters
     * from the provided range.
     *
     * @tparam T The type of the character range (`size()` and `operator[]`: std::string_view,
     *           std::string, std::array<char, N> ...; a C array or a string literal takes the overload below)
     * @param len The length of the random string to generate
     * @param range The range of characters to use in the string
     * @return A random string of the specified length
     * @throws std::invalid_argument if @p range is empty, as generate_secure_random_string() does
     *         (an empty range used to build `uniform_int_distribution{0, SIZE_MAX}` and read past it)
     */
    template <typename T>
    static std::string
    generate_random_string(std::size_t len, T const &range) {
        if (range.size() == 0)
            throw std::invalid_argument("Character range cannot be empty");
        thread_local auto rng    = random_generator<>();
        auto              dist   = std::uniform_int_distribution<std::size_t>{0, range.size() - 1};
        auto              result = std::string(len, '\0');
        std::generate_n(std::begin(result), len, [&]() { return range[dist(rng)]; });
        return result;
    }

    /**
     * @brief Generate a random string using characters from a character array or a string literal
     *
     * The array is taken by reference, so its extent is known: every character is in the alphabet,
     * except a trailing NUL, which is read as a literal's terminator and dropped (`"abc"` is the
     * three-letter alphabet). It used to take `const T range[N]` -- adjusted to a pointer, `N` never
     * deduced, not even `static` -- so the call it documents did not compile (Huly QB-343).
     *
     * @tparam N The extent of the character array
     * @param len The length of the random string to generate
     * @param range The array of characters to use in the string
     * @return A random string of the specified length
     * @throws std::invalid_argument if the alphabet is empty (`""`)
     */
    template <std::size_t N>
    static std::string
    generate_random_string(std::size_t len, const char (&range)[N]) {
        return generate_random_string(len, std::string_view(range, N - (range[N - 1] == '\0' ? 1 : 0)));
    }

#ifdef QB_HAS_SSL
    /**
     * @brief Generate a cryptographically secure random string
     *
     * Creates a random string of the specified length using OpenSSL's RAND_bytes
     * for cryptographic security. This method is suitable for generating passwords,
     * tokens, session IDs, and other security-critical random strings.
     *
     * @param len The length of the random string to generate
     * @param range The range of characters to use (default: alphanumeric)
     * @return A cryptographically secure random string
     * @throws std::runtime_error if the random number generation fails
     * @note This method uses OpenSSL's CSPRNG which is suitable for cryptographic use.
     *       For non-cryptographic purposes (e.g., testing), use generate_random_string().
     */
    static std::string generate_secure_random_string(std::size_t len, std::string_view range = range_alpha_numeric);

    /**
     * @class base64
     * @brief Base64 encoding and decoding utilities
     *
     * This nested class provides methods for encoding and decoding data
     * in Base64 format, which is commonly used for representing binary data
     * in a text format that can be safely transmitted in environments that only
     * support ASCII.
     */
    class base64 {
    public:
        /**
         * @brief Encode a string to Base64
         *
         * Converts a string containing arbitrary binary data to a Base64-encoded
         * string that contains only ASCII characters.
         *
         * @param input The string to encode
         * @return The Base64-encoded string
         */
        static std::string encode(const std::string &input);

        /**
         * @brief Decode a Base64 string
         *
         * Converts a Base64-encoded string back to its original binary form.
         *
         * @param base64 The Base64-encoded string to decode
         * @return The decoded binary string
         */
        static std::string decode(const std::string &base64);
    };
#endif // QB_HAS_SSL

    // ---- OpenSSL-free members -------------------------------------------------
    // Defined in qb/source/io/src/crypto_core.cpp, which is compiled whether or
    // not OpenSSL is present. Do not move OpenSSL-dependent code between here
    // and the closing marker below.

    /**
     * @brief Convert a binary string to a hexadecimal string
     *
     * Converts each byte in the input string to a two-character hexadecimal
     * representation, using characters from the specified range.
     *
     * @param input The binary string to convert
     * @param range The range of characters to use for hexadecimal digits (default:
     * uppercase)
     * @return The hexadecimal string representation
     */
    static std::string to_hex_string(const std::string &input, std::string_view const &range = range_hex_upper);

    /**
     * @brief Get the numeric value of a hexadecimal digit
     *
     * Converts a hexadecimal digit character to its numeric value (0-15).
     *
     * @param hex_digit The hexadecimal digit character
     * @return The numeric value of the digit, or -1 if the character is not a valid hex
     * digit
     */
    static int hex_value(unsigned char hex_digit) noexcept;

    /**
     * @brief Convert a hexadecimal string to a formatted string
     *
     * Converts a string of hexadecimal bytes to a formatted string representation.
     *
     * @param input The hexadecimal string to convert
     * @return The formatted string
     */
    static std::string hex_to_string(const std::string &input);

#ifdef QB_HAS_SSL
    /**
     * @brief Calculate a hash from an input stream using a specified digest algorithm
     *
     * Computes a cryptographic hash of the data in the input stream using
     * the specified OpenSSL message digest.
     *
     * @param stream The input stream containing the data to hash
     * @param md The OpenSSL message digest to use
     * @return The raw digest bytes, not hex (to_hex_string() encodes them); empty when OpenSSL refused the digest
     */
    static std::string evp(std::istream &stream, const EVP_MD *md);

    /**
     * @brief Calculate an MD5 hash of a string
     *
     * Computes the MD5 hash of the input string, `iterations` times over. An EMPTY string means the digest was not
     * computed -- OpenSSL refused it --: a program that compares two digests must refuse the empty one.
     *
     * @param input The string to hash
     * @param iterations Number of times to apply the hash function (default: 1)
     * @return The MD5 digest as raw bytes, not hex (to_hex_string() encodes it), or an empty string: see above
     */
    static std::string md5(const std::string &input, std::size_t iterations = 1);

    /**
     * @brief Calculate an MD5 hash of data from an input stream
     *
     * Computes the MD5 hash of the data in the stream, `iterations` times over. An EMPTY string means the digest was
     * not computed -- OpenSSL refused it --: a program that compares two digests must refuse the empty one.
     *
     * @param stream The input stream containing the data to hash
     * @param iterations Number of times to apply the hash function (default: 1)
     * @return The MD5 digest as raw bytes, not hex (to_hex_string() encodes it), or an empty string: see above
     */
    static std::string md5(std::istream &stream, std::size_t iterations = 1);

    /**
     * @brief Calculate a SHA-1 hash of a string
     *
     * Computes the SHA-1 hash of the input string, `iterations` times over. An EMPTY string means the digest was not
     * computed -- OpenSSL refused it --: a program that compares two digests must refuse the empty one.
     *
     * @param input The string to hash
     * @param iterations Number of times to apply the hash function (default: 1)
     * @return The SHA-1 digest as raw bytes, not hex (to_hex_string() encodes it), or an empty string: see above
     */
    static std::string sha1(const std::string &input, std::size_t iterations = 1);

    /**
     * @brief Calculate a SHA-1 hash of data from an input stream
     *
     * Computes the SHA-1 hash of the data in the stream, `iterations` times over. An EMPTY string means the digest was
     * not computed -- OpenSSL refused it --: a program that compares two digests must refuse the empty one.
     *
     * @param stream The input stream containing the data to hash
     * @param iterations Number of times to apply the hash function (default: 1)
     * @return The SHA-1 digest as raw bytes, not hex (to_hex_string() encodes it), or an empty string: see above
     */
    static std::string sha1(std::istream &stream, std::size_t iterations = 1);

    /**
     * @brief Calculate a SHA-256 hash of a string
     *
     * Computes the SHA-256 hash of the input string, `iterations` times over. An EMPTY string means the digest was not
     * computed -- OpenSSL refused it --: a program that compares two digests must refuse the empty one.
     *
     * @param input The string to hash
     * @param iterations Number of times to apply the hash function (default: 1)
     * @return The SHA-256 digest as raw bytes, not hex (to_hex_string() encodes it), or an empty string: see above
     */
    static std::string sha256(const std::string &input, std::size_t iterations = 1);

    /**
     * @brief Calculate a SHA-256 hash of data from an input stream
     *
     * Computes the SHA-256 hash of the data in the stream, `iterations` times over. An EMPTY string means the digest
     * was not computed -- OpenSSL refused it --: a program that compares two digests must refuse the empty one.
     *
     * @param stream The input stream containing the data to hash
     * @param iterations Number of times to apply the hash function (default: 1)
     * @return The SHA-256 digest as raw bytes, not hex (to_hex_string() encodes it), or an empty string: see above
     */
    static std::string sha256(std::istream &stream, std::size_t iterations = 1);

    /**
     * @brief Calculate a SHA-512 hash of a string
     *
     * Computes the SHA-512 hash of the input string, `iterations` times over. An EMPTY string means the digest was not
     * computed -- OpenSSL refused it --: a program that compares two digests must refuse the empty one.
     *
     * @param input The string to hash
     * @param iterations Number of times to apply the hash function (default: 1)
     * @return The SHA-512 digest as raw bytes, not hex (to_hex_string() encodes it), or an empty string: see above
     */
    static std::string sha512(const std::string &input, std::size_t iterations = 1);

    /**
     * @brief Calculate a SHA-512 hash of data from an input stream
     *
     * Computes the SHA-512 hash of the data in the stream, `iterations` times over. An EMPTY string means the digest
     * was not computed -- OpenSSL refused it --: a program that compares two digests must refuse the empty one.
     *
     * @param stream The input stream containing the data to hash
     * @param iterations Number of times to apply the hash function (default: 1)
     * @return The SHA-512 digest as raw bytes, not hex (to_hex_string() encodes it), or an empty string: see above
     */
    static std::string sha512(std::istream &stream, std::size_t iterations = 1);

    /**
     * @brief Derive a key using PBKDF2
     *
     * Uses the PBKDF2 (Password-Based Key Derivation Function 2) algorithm
     * to derive a key from a password and salt.
     *
     * @param password The password to derive the key from
     * @param salt The salt to use in the derivation process
     * @param iterations Number of iterations to use in the derivation
     * @param key_size Size of the derived key in bytes
     * @return The derived key, or an empty string when none was derived: a @p key_size of 0 or less, a password or a salt
     *         past INT_MAX, a refusal of OpenSSL's
     */
    static std::string pbkdf2(const std::string &password, const std::string &salt, int iterations, int key_size);

    /**
     * @brief Encode binary data to Base64
     *
     * Converts binary data to a Base64-encoded string. This method does not
     * include newline characters in the output.
     *
     * @param data Pointer to the binary data to encode
     * @param len Length of the binary data in bytes
     * @return The Base64-encoded string
     */
    static std::string base64_encode(const unsigned char *data, size_t len);

    /**
     * @brief Decode a Base64 string to binary data
     *
     * Converts a Base64-encoded string back to its original binary form.
     *
     * @param input The Base64-encoded string to decode
     * @return The decoded binary data as a vector of unsigned chars
     */
    static std::vector<unsigned char> base64_decode(const std::string &input);

    /**
     * @brief Calculate an HMAC-SHA256 hash
     *
     * Computes an HMAC-SHA256 hash of the input data using the provided key.
     *
     * @param key The key to use for the HMAC computation
     * @param data The data to hash
     * @return The HMAC-SHA256 hash as a vector of unsigned chars
     */
    static std::vector<unsigned char> hmac_sha256(const std::vector<unsigned char> &key, const std::string &data);

    /**
     * @brief Calculate a SHA-256 hash of binary data
     *
     * Computes the SHA-256 hash of the input binary data.
     *
     * @param data The binary data to hash
     * @return The SHA-256 hash as a vector of unsigned chars
     */
    static std::vector<unsigned char> sha256(const std::vector<unsigned char> &data);
#endif // QB_HAS_SSL

    /**
     * @brief XOR two byte arrays
     *
     * Performs a bitwise XOR operation between corresponding bytes of two arrays.
     *
     * @param a The first byte array
     * @param b The second byte array
     * @return The result of XORing the two arrays
     * @throws std::runtime_error if the arrays have different sizes
     */
    static std::vector<unsigned char> xor_bytes(const std::vector<unsigned char> &a, const std::vector<unsigned char> &b);

#ifdef QB_HAS_SSL
    /**
     * @brief Generate cryptographically secure random bytes
     *
     * Uses OpenSSL's RAND_bytes to generate secure random bytes.
     *
     * @param size Number of random bytes to generate
     * @return Vector containing the random bytes
     */
    static std::vector<unsigned char> generate_random_bytes(size_t size);

    /**
     * @brief Generate a random initialization vector (IV)
     *
     * Creates an IV of appropriate size for the specified algorithm.
     *
     * @param algorithm The symmetric algorithm for which to generate the IV
     * @return Vector containing the random IV
     */
    static std::vector<unsigned char> generate_iv(SymmetricAlgorithm algorithm);

    /**
     * @brief Generate a random key
     *
     * Creates a key of appropriate size for the specified algorithm.
     *
     * @param algorithm The symmetric algorithm for which to generate the key
     * @return Vector containing the random key
     */
    static std::vector<unsigned char> generate_key(SymmetricAlgorithm algorithm);

    /**
     * @brief Encrypt data using a symmetric algorithm
     *
     * Encrypts the provided data using the specified algorithm, key, and IV.
     * For GCM mode, also computes and appends an authentication tag.
     *
     * @param plaintext The data to encrypt
     * @param key The encryption key
     * @param iv The initialization vector
     * @param algorithm The encryption algorithm to use
     * @param aad Additional authenticated data (for AEAD modes like GCM)
     * @return Vector containing the encrypted data
     */
    static std::vector<unsigned char> encrypt(const std::vector<unsigned char> &plaintext, const std::vector<unsigned char> &key,
                                              const std::vector<unsigned char> &iv, SymmetricAlgorithm algorithm,
                                              const std::vector<unsigned char> &aad = {});

    /**
     * @brief Decrypt data using a symmetric algorithm
     *
     * Decrypts the provided data using the specified algorithm, key, and IV.
     * For GCM mode, also verifies the authentication tag.
     *
     * @param ciphertext The data to decrypt
     * @param key The decryption key
     * @param iv The initialization vector
     * @param algorithm The encryption algorithm that was used
     * @param aad Additional authenticated data (for AEAD modes like GCM)
     * @return Vector containing the decrypted data or empty if authentication fails
     */
    static std::vector<unsigned char> decrypt(const std::vector<unsigned char> &ciphertext, const std::vector<unsigned char> &key,
                                              const std::vector<unsigned char> &iv, SymmetricAlgorithm algorithm,
                                              const std::vector<unsigned char> &aad = {});

    /**
     * @brief Compute a generic hash using the specified algorithm
     *
     * @param data The data to hash
     * @param algorithm The hash algorithm to use
     * @return Vector containing the hash
     */
    static std::vector<unsigned char> hash(const std::vector<unsigned char> &data, DigestAlgorithm algorithm);

    /**
     * @brief Compute an HMAC using the specified algorithm
     *
     * @param data The data to authenticate
     * @param key The authentication key
     * @param algorithm The hash algorithm to use
     * @return Vector containing the HMAC
     */
    static std::vector<unsigned char> hmac(const std::vector<unsigned char> &data, const std::vector<unsigned char> &key,
                                           DigestAlgorithm algorithm);
#endif // QB_HAS_SSL

    /**
     * @brief Compare two byte arrays in constant time to prevent timing attacks
     *
     * This function compares two byte arrays without short-circuit evaluation,
     * ensuring the comparison takes the same amount of time regardless of
     * how many bytes match. This prevents timing attacks that could leak
     * information about the expected value (e.g., HMAC or password hashes).
     *
     * @param a First byte array to compare
     * @param b Second byte array to compare
     * @return true if the arrays are identical, false otherwise
     * @note The execution time depends only on the length of the arrays,
     *       not on their content. Arrays of different lengths always return false.
     */
    static bool constant_time_compare(const std::vector<unsigned char> &a, const std::vector<unsigned char> &b) noexcept;

    // ---- end of the OpenSSL-free members --------------------------------------

#ifdef QB_HAS_SSL
    /**
     * @brief Generate an RSA key pair
     *
     * @param bits The key size in bits (e.g., 2048, 3072, 4096)
     * @return Pair of strings containing PEM-encoded private and public keys
     */
    static std::pair<std::string, std::string> generate_rsa_keypair(int bits = 2048);

    /**
     * @brief Generate an EC key pair
     *
     * @param curve The curve name (e.g., "prime256v1", "secp384r1", "secp521r1")
     * @return Pair of strings containing PEM-encoded private and public keys
     */
    static std::pair<std::string, std::string> generate_ec_keypair(const std::string &curve = "prime256v1");

    /**
     * @brief Sign data using an RSA private key
     *
     * @param data The data to sign
     * @param private_key PEM-encoded private key
     * @param digest The digest algorithm to use
     * @return Vector containing the signature
     */
    static std::vector<unsigned char> rsa_sign(const std::vector<unsigned char> &data, const std::string &private_key,
                                               DigestAlgorithm digest = DigestAlgorithm::SHA256);

    /**
     * @brief Verify an RSA signature
     *
     * @param data The data that was signed
     * @param signature The signature to verify
     * @param public_key PEM-encoded public key
     * @param digest The digest algorithm that was used
     * @return True if the signature is valid
     */
    static bool rsa_verify(const std::vector<unsigned char> &data, const std::vector<unsigned char> &signature, const std::string &public_key,
                           DigestAlgorithm digest = DigestAlgorithm::SHA256);

    /**
     * @brief Sign data using an EC private key
     *
     * @param data The data to sign
     * @param private_key PEM-encoded private key
     * @param digest The digest algorithm to use
     * @return Vector containing the signature
     */
    static std::vector<unsigned char> ec_sign(const std::vector<unsigned char> &data, const std::string &private_key,
                                              DigestAlgorithm digest = DigestAlgorithm::SHA256);

    /**
     * @brief Verify an EC signature
     *
     * @param data The data that was signed
     * @param signature The signature to verify
     * @param public_key PEM-encoded public key
     * @param digest The digest algorithm that was used
     * @return True if the signature is valid
     */
    static bool ec_verify(const std::vector<unsigned char> &data, const std::vector<unsigned char> &signature, const std::string &public_key,
                          DigestAlgorithm digest = DigestAlgorithm::SHA256);

    /**
     * @brief Fill a vector with secure random bytes
     *
     * @param buffer The vector to fill
     * @return True if successful
     */
    static bool secure_random_fill(std::vector<unsigned char> &buffer);

    /**
     * @brief Convert a digest algorithm enum to its corresponding EVP_MD
     *
     * @param algorithm The digest algorithm
     * @return Pointer to the EVP_MD structure
     */
    static const EVP_MD *get_evp_md(DigestAlgorithm algorithm);
#endif // QB_HAS_SSL

    // New types for added functions
    /** @brief Parameters for the Argon2 algorithm */
    struct Argon2Params {
        uint32_t    t_cost;      /**< @brief Time cost (number of iterations, e.g., passes over memory). */
        uint32_t    m_cost;      /**< @brief Memory cost in KiB (kilobytes). */
        uint32_t    parallelism; /**< @brief Degree of parallelism (number of threads). */
        std::string salt; /**< @brief Salt for the hash function. If empty, a random salt might be used or implied by specific functions. */

        Argon2Params()
            : t_cost(3)
            , m_cost(1 << 16)
            , parallelism(1) {}
    };

    /** @brief Variants of the Argon2 algorithm */
    enum class Argon2Variant {
        Argon2d, // Optimized for resistance to GPU attacks, but vulnerable to
                 // side-channel attacks
        Argon2i, // Optimized for resistance to side-channel attacks
        Argon2id // Hybrid, recommended for most use cases
    };

    /** @brief Key derivation algorithms */
    enum class KdfAlgorithm { PBKDF2, HKDF, Argon2 };

    /**
     * @brief Operation modes for elliptic curve encryption.
     * @warning `STANDARD` is AES-256-CBC with **no MAC**: the ciphertext is unauthenticated, so a
     *          tampered message decrypts without error and the mode is malleable / padding-oracle
     *          prone. Its name notwithstanding, it is not the safe choice — it exists for
     *          interoperability with peers that require it. `AES_GCM` (the default for
     *          `ecies_encrypt`/`ecies_decrypt`) and `CHACHA20` are AEAD and authenticate the
     *          ciphertext; prefer them unless a peer forces otherwise.
     */
    enum class ECIESMode { STANDARD, AES_GCM, CHACHA20 };

    /** @brief Format for envelope encryption outputs */
    enum class EnvelopeFormat {
        RAW,   // Raw data (IV + ciphertext + tag)
        JSON,  // JSON format with metadata
        BASE64 // Base64 format with delimiters
    };

#ifdef QB_HAS_SSL
    /**
     * @brief Key derivation based on Argon2
     *
     * Implements the Argon2 algorithm (2id by default) to derive a secure key from
     * a password. Argon2 is designed to be resistant to dedicated hardware attacks
     * by using a large amount of memory and parallel operations.
     *
     * @param password Input password
     * @param key_length Length of the key to generate (in bytes)
     * @param params Parameters for the Argon2 algorithm
     * @param variant Argon2 variant to use
     * @return The derived key
     */
    static std::vector<unsigned char> argon2_kdf(const std::string &password, size_t key_length, const Argon2Params &params,
                                                 Argon2Variant variant = Argon2Variant::Argon2id);

    /**
     * @brief Key derivation with HKDF (HMAC-based Key Derivation Function)
     *
     * Implements HKDF according to RFC 5869 to derive one or more keys from
     * input key material. HKDF is particularly useful for extracting entropy
     * from a non-uniform source and extending it to the desired size.
     *
     * @param input_key_material Input key material
     * @param salt Optional salt for the extraction step
     * @param info Contextual information for the expansion step
     * @param output_length Length of the key to generate
     * @param digest Hash algorithm to use
     * @return The derived key
     */
    static std::vector<unsigned char> hkdf(const std::vector<unsigned char> &input_key_material, const std::vector<unsigned char> &salt,
                                           const std::vector<unsigned char> &info, size_t output_length,
                                           DigestAlgorithm digest = DigestAlgorithm::SHA256);

    /**
     * @brief High-level function to derive a key from a password
     *
     * Provides a unified interface for different key derivation algorithms.
     * Recommendations:
     * - For passwords: Argon2
     * - For deriving additional keys from an existing key: HKDF
     * - For compatibility with existing systems: PBKDF2
     *
     * @param password Password or input key
     * @param salt Salt for derivation
     * @param key_length Length of the key to generate
     * @param algorithm Derivation algorithm to use
     * @param iterations Number of iterations (for PBKDF2)
     * @param argon2_params Parameters for Argon2 (ignored if another algorithm is used)
     * @return The derived key
     */
    static std::vector<unsigned char> derive_key(const std::string &password, const std::vector<unsigned char> &salt, size_t key_length,
                                                 KdfAlgorithm algorithm = KdfAlgorithm::Argon2, int iterations = 10000,
                                                 const Argon2Params &argon2_params = Argon2Params());

    /**
     * @brief Generate a secure token with optional TTL
     *
     * Creates a token containing the specified payload, encrypted and authenticated.
     * The token can optionally include an expiration time.
     *
     * @param payload The payload to include in the token
     * @param key The key to use for encryption
     * @param ttl Token lifetime as a `qb::duration` (zero = no expiration)
     * @return The generated token
     */
    static std::string generate_token(const std::string &payload, const std::vector<unsigned char> &key,
                                      qb::duration ttl = qb::duration::zero());

    /**
     * @brief Verify and decrypt a token
     *
     * Verifies the token's authenticity and expiration time, and returns the payload.
     * Returns an empty string if the token is invalid or expired.
     *
     * @param token The token to verify
     * @param key The key used for encryption
     * @return The payload or empty string if invalid/expired
     * @throws std::bad_alloc if there is no memory to judge the token: it is not refused then
     */
    static std::string verify_token(const std::string &token, const std::vector<unsigned char> &key);

    /**
     * @brief Base64URL encode
     *
     * Encodes data using Base64URL (a variant of Base64 that is
     * safe for use in URLs and filenames).
     *
     * @param data The data to encode
     * @return Base64URL encoded string
     */
    static std::string base64url_encode(const std::vector<unsigned char> &data);

    /**
     * @brief Base64URL decode
     *
     * Decodes data from Base64URL format.
     *
     * @param input The Base64URL encoded string
     * @return Decoded data
     */
    static std::vector<unsigned char> base64url_decode(const std::string &input);

    /**
     * @brief Generate a secure random salt
     *
     * @param length Length of the salt in bytes
     * @return The generated salt
     */
    static std::vector<unsigned char> generate_salt(size_t length);

    /**
     * @brief Hash a password securely using Argon2
     *
     * @param password The password to hash
     * @param variant Argon2 variant to use
     * @return String containing the formatted hash with parameters
     * @throws std::runtime_error if the password cannot be hashed: Argon2 takes 64 MiB, and there may be none left
     */
    static std::string hash_password(const std::string &password, Argon2Variant variant = Argon2Variant::Argon2id);

    /**
     * @brief Verify a password against a stored hash
     *
     * @param password The password to verify
     * @param hash The stored hash
     * @return True if the password matches the hash; false if it does not, or if `hash` is no hash
     * @throws std::runtime_error if the password could not be judged, for want of the memory (64 MiB for a hash
     *         hash_password() made) or of a thread: that is no answer about the password
     */
    static bool verify_password(const std::string &password, const std::string &hash);

    /**
     * @brief Generate Ed25519 signing key pair.
     *
     * Generates an Ed25519 signing key pair, designed for speed and security.
     *
     * @return Pair of PEM-encoded strings (private key, public key).
     */
    static std::pair<std::string, std::string> generate_ed25519_keypair();

    /**
     * @brief Generate Ed25519 keypair returning raw byte vectors
     *
     * @return Raw private-key and public-key byte vectors, in that order
     */
    static std::pair<std::vector<unsigned char>, std::vector<unsigned char>> generate_ed25519_keypair_bytes();

    /**
     * @brief Sign data using Ed25519 private key.
     *
     * Signs data with the Ed25519 algorithm using a PEM-encoded private key.
     *
     * @param data Data to sign.
     * @param private_key Ed25519 private key in PEM format.
     * @return Signature bytes.
     */
    static std::vector<unsigned char> ed25519_sign(const std::vector<unsigned char> &data, const std::string &private_key);

    /**
     * @brief Sign data using Ed25519 with raw private key bytes
     *
     * Signe des données avec l'algorithme Ed25519.
     *
     * @param data Données à signer
     * @param private_key Raw Ed25519 private-key bytes
     * @return Signature
     */
    static std::vector<unsigned char> ed25519_sign(const std::vector<unsigned char> &data, const std::vector<unsigned char> &private_key);

    /**
     * @brief Verify Ed25519 signature.
     *
     * Verifies an Ed25519 signature using a PEM-encoded public key.
     *
     * @param data Data that was signed.
     * @param signature Signature to verify.
     * @param public_key Ed25519 public key in PEM format.
     * @return True if the signature is valid.
     */
    static bool ed25519_verify(const std::vector<unsigned char> &data, const std::vector<unsigned char> &signature,
                               const std::string &public_key);

    /**
     * @brief Verify Ed25519 signature with raw public key bytes
     *
     * Vérifie une signature Ed25519.
     *
     * @param data Données qui ont été signées
     * @param signature Signature à vérifier
     * @param public_key Raw Ed25519 public-key bytes
     * @return Vrai si la signature est valide
     */
    static bool ed25519_verify(const std::vector<unsigned char> &data, const std::vector<unsigned char> &signature,
                               const std::vector<unsigned char> &public_key);

    /**
     * @brief Generate X25519 key pair for key exchange.
     *
     * Generates an X25519 key pair for Elliptic Curve Diffie-Hellman (ECDH) key exchange.
     *
     * @return Pair of PEM-encoded strings (private key, public key).
     */
    static std::pair<std::string, std::string> generate_x25519_keypair();

    /**
     * @brief Generate X25519 keypair returning raw byte vectors
     *
     * Génère une paire de clés X25519 pour l'échange de clés
     * Diffie-Hellman sur courbe elliptique.
     *
     * @return Raw private-key and public-key byte vectors, in that order
     */
    static std::pair<std::vector<unsigned char>, std::vector<unsigned char>> generate_x25519_keypair_bytes();

    /**
     * @brief X25519 key exchange
     *
     * Derives a shared secret using the X25519 algorithm.
     *
     * @param private_key X25519 private key in vector format
     * @param peer_public_key Peer's public key in vector format
     * @return Shared secret
     */
    static std::vector<unsigned char> x25519_key_exchange(const std::vector<unsigned char> &private_key,
                                                          const std::vector<unsigned char> &peer_public_key);

    /**
     * @brief X25519 key exchange with PEM keys
     *
     * Derives a shared secret using the X25519 algorithm.
     *
     * @param private_key_pem X25519 private key in PEM format
     * @param peer_public_key_pem Peer's public key in PEM format
     * @return Shared secret
     */
    static std::vector<unsigned char> x25519_key_exchange(const std::string &private_key_pem, const std::string &peer_public_key_pem);

    /**
     * @brief Random initialization vector for one-time use
     *
     * Generates a random initialization vector guaranteed to be unique, by including
     * a counter and timestamp to avoid duplicates.
     *
     * @param size Size of the initialization vector in bytes
     * @return One-time use IV
     */
    static std::vector<unsigned char> generate_unique_iv(size_t size = 12);

    /**
     * @brief Authenticated encryption of data with additional authentication
     *
     * Encrypts data with authentication, adding metadata
     * protected by integrity (e.g., user ID, timestamp).
     * The metadata is included in the AAD for authenticated encryption.
     *
     * @param plaintext Data to encrypt
     * @param key Encryption key
     * @param metadata Metadata to protect (not encrypted but authenticated)
     * @param algorithm Algorithm to use
     * @return Encrypted data (with IV, AAD and tag) in structured format
     */
    static std::string encrypt_with_metadata(const std::vector<unsigned char> &plaintext, const std::vector<unsigned char> &key,
                                             const std::string &metadata, SymmetricAlgorithm algorithm = SymmetricAlgorithm::AES_256_GCM);

    /**
     * @brief Decryption and verification of data and metadata integrity
     *
     * Decrypts data protected by encrypt_with_metadata and verifies
     * the integrity of the metadata.
     *
     * @param ciphertext Structured encrypted data
     * @param key Decryption key
     * @param algorithm Algorithm used for encryption
     * @return Structure containing the decrypted data and verified metadata,
     *         or empty optional value if authentication fails
     * @throws std::bad_alloc if there is no memory to judge the envelope: it is not refused then
     */
    static std::optional<std::pair<std::vector<unsigned char>, std::string>>
    decrypt_with_metadata(const std::string &ciphertext, const std::vector<unsigned char> &key,
                          SymmetricAlgorithm algorithm = SymmetricAlgorithm::AES_256_GCM);

    // ECIES functions

    // ECIES encryption (using X25519 and AEAD)
    static std::pair<std::vector<unsigned char>, std::vector<unsigned char>>
    ecies_encrypt(const std::vector<unsigned char> &data, const std::vector<unsigned char> &recipient_public_key,
                  const std::vector<unsigned char> &optional_shared_info = {}, ECIESMode mode = ECIESMode::AES_GCM);

    // ECIES decryption
    static std::vector<unsigned char> ecies_decrypt(const std::vector<unsigned char> &encrypted_data,
                                                    const std::vector<unsigned char> &ephemeral_public_key,
                                                    const std::vector<unsigned char> &recipient_private_key,
                                                    const std::vector<unsigned char> &optional_shared_info = {},
                                                    ECIESMode                         mode                 = ECIESMode::AES_GCM);

private:
    /**
     * @brief decrypt()'s body, with an AEAD authentication failure kept apart from an empty plaintext
     *
     * decrypt() returns an empty vector for both, which is its documented contract; the metadata envelope
     * needs the difference -- read as a failure, an authentic envelope over an empty plaintext never
     * opened (Huly QB-346).
     * @return The plaintext (possibly empty), or std::nullopt when AEAD authentication failed; every other
     *         failure throws, exactly as decrypt() does.
     */
    static std::optional<std::vector<unsigned char>> decrypt_authenticated(const std::vector<unsigned char> &ciphertext,
                                                                           const std::vector<unsigned char> &key,
                                                                           const std::vector<unsigned char> &iv, SymmetricAlgorithm algorithm,
                                                                           const std::vector<unsigned char> &aad);
#endif // QB_HAS_SSL
};

#ifdef QB_HAS_SSL
namespace detail {

/**
 * @brief What a call of `qb::crypto` or `qb::jwt` does with the thread's OpenSSL error queue (Huly QB-1284).
 *
 * These calls are paid for each message, so one that succeeds makes no call into the queue: it runs what it ran in
 * 3.3.0, and leaves nothing there, since OpenSSL queues nothing for a call it serves. (`md5()`, `sha1()`, `sha256()`
 * and `sha512()` of a string, which ignored OpenSSL's answer, read it: two to four instructions a call. Asked for more
 * than one iteration, the three SHA digests and their stream forms digest on ONE context, where each iteration was a
 * one-shot call that fetched the digest and allocated a context of its own: an iteration past the first runs some
 * 2 200 instructions fewer, and OpenSSL has nothing left to refuse in the middle. MD5's one-shot neither fetches nor
 * allocates, and stays.) Nothing is read before the call either, so a call OpenSSL refuses cannot tell the entries it
 * queued from entries the thread's queue already held.
 * `failed()` is what a call does that OpenSSL refuses with a reason in the queue, in one place: it reads the queue's
 * OLDEST entry -- the call's own first when the queue was empty before it, the reason 3.3.0 named: "rsa routines::
 * digest too big for rsa key", where the call's last entry is "Provider routines::RSA lib" -- and leaves the queue
 * EMPTY. After such a call, whether it throws or answers by value (a signature that is well formed and does not
 * verify, PBKDF2's empty key), none of its entries is left to turn the next `SSL_get_error()` of a TLS session on the
 * thread into `SSL_ERROR_SSL`. A change of behaviour against 3.3.0, which took the oldest entry off when it threw and
 * left the rest, and left the queue alone, OpenSSL's entries in it, when it answered by value: the entries ANOTHER
 * call left in the queue before this one (the program's own, another library's, a failed TLS call's) go with the
 * call's, their marks too, and the oldest of them is the one named -- the program's when it had left one: the call's
 * own first cannot be told from it, since nothing is read before the call. A program reads its own entries before it
 * calls `qb::crypto`. A call that queued nothing and throws names the oldest entry too, OpenSSL's text for no error
 * ("error:00000000:lib(0)::reason(0)") from an empty queue: `hmac()` given an empty key.
 *
 * A refusal for which OpenSSL queues nothing leaves the thread's queue as it was, with no call into it, as in 3.3.0:
 * an AEAD tag that does not verify -- `decrypt()`'s empty result and what is built on it, `verify_token()`,
 * `decrypt_with_metadata()`, `ecies_decrypt()` --, which a peer sends at will, and an ECDSA signature that is not DER
 * (`ec_verify()`). Read on OpenSSL 3.5.7, 3.6.3 and 4.0.3: none queues an entry for either; OpenSSL 4.1 queues one
 * for the tag, which `refused_tag()` takes away alone -- in a build against OpenSSL 4 the tag's site looks at the
 * queue's newest entry for it, one call. So is a refusal qb decides without asking OpenSSL -- a token whose shape is
 * wrong, a key of the wrong length: the queue is not touched.
 *
 * What neither rule reaches, in 3.3.0 as now: a call OpenSSL SERVES can leave an entry of OpenSSL's when an
 * allocation was refused inside it and OpenSSL went on without it (`hmac()`, `hkdf()`, a key pair, a signature, a
 * signature's check); taking it off would need a read of the queue on every call that succeeds. An allocation refused
 * inside a refusal that leaves the queue alone leaves OpenSSL's entry there the same way.
 *
 * Declared first in a member that names OpenSSL's reason. Defined at the end of crypto.cpp.
 */
class openssl_error_drain {
public:
    /// Nothing before the call (above): with failed(), the one place that decides what such a call does to the queue.
    openssl_error_drain() noexcept = default;

    /// OpenSSL refused the call: the queue's first entry, OpenSSL's packed code (0 from an empty queue), the queue emptied.
    unsigned long failed() const noexcept;
    /// failed(), for a refusal told by value that OpenSSL queued a reason for: `return verified || errors.refused();`.
    bool
    refused() const noexcept {
        failed();
        return false;
    }
    /// failed(), for a refusal told in the call's own words: `throw std::runtime_error(errors.refused("..."));`.
    const char *
    refused(const char *what) const noexcept {
        failed();
        return what;
    }
#if OPENSSL_VERSION_NUMBER >= 0x30300000L
    /// OpenSSL from 4.1 queues one entry for an AEAD tag that does not verify, "Provider routines::bad decrypt" (read
    /// on 4.1.1; 3.5.7, 3.5.10, 3.6.3 and 4.0.3 queue none). The queue's NEWEST entry is taken away when it is that
    /// one -- that library, that reason -- and only then: a provider that queues nothing, or a library older than the
    /// headers, costs the program no entry of its own, but one that says the very same, is the queue's newest and
    /// carries no mark: nothing tells it from OpenSSL's. An entry that carries a mark was there before the call, and
    /// stays, with its mark. Called by the tag's site in every build against OpenSSL 4 --
    /// one built against 4.0 runs on a 4.1 library --, never in a build against 3; compiled wherever OpenSSL can take
    /// one entry off the queue (ERR_pop(), 3.3), so that its case runs there.
    void refused_tag() const noexcept;
#endif
    /// failed(), then `what`, `name` and `then` followed by OpenSSL's text for the entry ("Failed to parse PEM key:
    /// error:1E08010C:DECODER routines::unsupported"). The queue is emptied before the text is built: an allocation
    /// that fails here leaves neither an entry nor a mark. The parts are C strings, a word each: the call, made on a
    /// refusal alone, passes them in registers, and puts nothing on the stack of the member that makes it.
    [[nodiscard]] std::string reason(const char *what = "", const char *name = "", const char *then = "") const;
};

/**
 * @brief The thread's OpenSSL error queue around a call paid once a connection or once a context: what the call
 *        queued is told apart from what it found by a mark (Huly QB-1284).
 *
 * `qb::io::ssl::Context`'s configuration calls (context.cpp) and the session of a connection a TLS listener accepts
 * (listener.cpp) open one. `code()` and `reason()` read the NEWEST entry queued since the scope began -- the entry
 * 3.3.0's `Context` named --, never one the scope found, not even one that says the same from the same line of
 * OpenSSL: what stands above the scope's mark is the call's. The end of the scope removes what was queued since it
 * began, whether the call was served or refused, leaving the entries the scope found, and their marks, as they were.
 * OpenSSL may drop those itself: its ring keeps 15 entries and drops the oldest past them, and some of its calls empty
 * the queue whole -- the chain loader `Context::identity()` calls, before it reads (and so `Context::server()`), and
 * the store loader `Context::trust_system()` calls, once it loaded (and so `Context::client()`); what the queue holds
 * is then the call's.
 *
 * OpenSSL counts the entries above a mark from 3.2 (`ERR_count_to_mark()`). 3.0 and 3.1 tell an entry of the call's
 * from the one found by what it says and where OpenSSL keeps it -- each entry holds its own copy --, and ask for the
 * mark when the two cannot be told apart so.
 *
 * A scope looks OpenSSL's thread state up when it begins and when it ends, which is why `qb::crypto` opens none
 * (`openssl_error_drain`). Defined at the end of crypto_asymmetric.cpp.
 */
class openssl_error_scope {
public:
    openssl_error_scope() noexcept;
    ~openssl_error_scope();
    openssl_error_scope(openssl_error_scope const &)            = delete;
    openssl_error_scope &operator=(openssl_error_scope const &) = delete;

    /// The newest entry queued since the scope began, OpenSSL's packed code; 0 when none was queued since.
    [[nodiscard]] unsigned long code() const noexcept;
    /// OpenSSL's text for code() ("error:0A0000B9:SSL routines::no cipher match"), or its text for no error
    /// ("error:00000000:lib(0)::reason(0)") when none was queued since the scope began.
    [[nodiscard]] std::string reason() const;
    /// What was queued since the scope began stays in the queue at its end, above what the scope found: the mark alone
    /// is removed. For a refusal whose entries the program reads back -- a TLS client's set-up.
    void
    keep() const noexcept {
        _kept = true;
    }

private:
    // The newest entry the scope found, as OpenSSL holds it: read by OpenSSL 3.0 and 3.1 alone, which have no count.
    const char   *_file  = nullptr;
    const char   *_func  = nullptr;
    const char   *_data  = nullptr;
    unsigned long _code  = 0;
    int           _line  = 0;
    int           _flags = 0;
    // The queue held an entry when the scope began: the newest carries the scope's mark. Cleared by code() when the
    // mark is found gone on OpenSSL 3.0 and 3.1.
    mutable bool _marked = false;
    mutable bool _kept   = false; // keep() was called
};

} // namespace detail
#endif // QB_HAS_SSL
} // namespace qb

#endif // QB_IO_CRYPTO_H
