/**
 * @file qb/io/crypto.cpp
 * @brief Implementation of cryptographic utilities
 *
 * This file contains the implementation of various cryptographic functions
 * including hash functions (MD5, SHA1, SHA256, SHA512), encoding/decoding
 * (Base64, Hex), and key derivation (PBKDF2). It provides a comprehensive
 * set of cryptographic utilities for the QB framework.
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

#include <openssl/err.h>
#include <openssl/proverr.h>
#include <qb/io/crypto.h>

namespace qb {

// Base64-decodes one chunk of text -- whole 4-character quanta, at most detail::openssl_max_chunk
// characters -- into `out`, the way both decoders always decoded: one BIO_read through a base64 BIO over a
// memory BIO. BIO_new_mem_buf and BIO_read take an int length, so text past INT_MAX is decoded chunk by
// chunk (Huly QB-973); base64 decodes quantum by quantum, so the chunks' outputs concatenate to the decode
// of the whole, and text up to INT_MAX is one chunk, exactly the former single call.
// Returns the bytes written (0 when nothing decodes) or -1 on an OpenSSL failure, whose entries its caller takes off
// the thread's queue on that branch (detail::openssl_error_drain, crypto.h).
static int
base64_decode_chunk(const char *text, int length, unsigned char *out, std::size_t capacity) noexcept {
    const detail::openssl_ptr<BIO> chain{BIO_new(BIO_f_base64())};
    BIO *const                     source = BIO_new_mem_buf(text, length);
    if (!chain || !source) {
        BIO_free(source); // LCOV_EXCL_LINE GCOVR_EXCL_LINE
        return -1;        // LCOV_EXCL_LINE GCOVR_EXCL_LINE
    }
    BIO_set_flags(chain.get(), BIO_FLAGS_BASE64_NO_NL);
    BIO_push(chain.get(), source); // the chain, `source` with it, is owned by its head from here
    return BIO_read(chain.get(), out, static_cast<int>(capacity < detail::openssl_max_chunk ? capacity : detail::openssl_max_chunk));
}

// Base64-encodes `len` bytes into `out`: exactly (len + 2) / 3 * 4 characters, the standard alphabet, '='
// padding, no newline -- the text the base64 BIO wrote. EVP_EncodeBlock takes an int and its output must
// fit one, so the input goes a chunk of whole 3-byte groups at a time: each chunk encodes to exactly its
// share of the text and only the last one carries padding (Huly QB-973). Writing straight into the
// caller's buffer also avoids the memory BIO, which refuses to grow past ~1.6 GB (BUF_MEM's
// LIMIT_BEFORE_EXPANSION): through it, no input past ~1.2 GB could be encoded at all.
static void
base64_encode_into(char *out, const unsigned char *in, std::size_t len) noexcept {
    constexpr std::size_t whole_groups = std::size_t{3} << 28; // 768 MiB of input, 1 GiB of text per call
    (void) detail::for_each_openssl_chunk(
        len,
        [&](std::size_t offset, int length) {
            // EVP_EncodeBlock NUL-terminates: the next chunk overwrites the NUL, and after the last one it
            // lands on the string's own terminator.
            out += EVP_EncodeBlock(reinterpret_cast<unsigned char *>(out), in + offset, length);
            return true;
        },
        whole_groups);
}

std::string
crypto::base64::encode(const std::string &input) noexcept {
    std::string base64((input.size() + 2) / 3 * 4, '\0');
    base64_encode_into(base64.data(), reinterpret_cast<const unsigned char *>(input.data()), input.size());
    return base64;
}

/// Returns Base64 decoded string from base64 input.
std::string
crypto::base64::decode(const std::string &base64) noexcept {
    std::string ascii;

    // Resize ascii, however, the size is a up to two bytes too large.
    ascii.resize((6 * base64.size()) / 8);

    std::size_t total   = 0;
    const bool  decoded = detail::for_each_openssl_chunk(base64.size(), [&](std::size_t offset, int length) {
        const int read =
            base64_decode_chunk(base64.data() + offset, length, reinterpret_cast<unsigned char *>(ascii.data()) + total, ascii.size() - total);
        if (read < 0)
            return detail::openssl_error_drain{}.refused();
        total += static_cast<std::size_t>(read);
        return true;
    });
    if (decoded && total > 0)
        ascii.resize(total);
    else
        ascii.clear();

    return ascii;
}

// The iterations of a digest past the first, on the context that made the first: `hash` digested over itself `rounds`
// times, in place. A context keeps its digest: begun again with none named, it fetches nothing and allocates nothing,
// where the one-shot SHA1(), SHA256() or SHA512() 3.3.0 called for each iteration fetched the digest and allocated a
// context every time. So OpenSSL can refuse the first digest, never an iteration in the middle, and an iteration of
// SHA-256 runs some 2 700 instructions where it ran 4 900 (counted, OpenSSL 3.5.7). False when OpenSSL refuses one
// all the same.
static bool
rehash(EVP_MD_CTX *context, std::string &hash, std::size_t rounds) noexcept {
    auto *const  octets = reinterpret_cast<unsigned char *>(&hash[0]);
    unsigned int length = 0;
    for (; rounds != 0; --rounds)
        if (EVP_DigestInit_ex(context, nullptr, nullptr) != 1 || EVP_DigestUpdate(context, octets, hash.size()) != 1
            || EVP_DigestFinal_ex(context, octets, &length) != 1)
            return false;
    return true;
}

// The digest of a stream, iterated, read `buffer_size` octets at a time: evp()'s body, and the stream forms of sha1(),
// sha256() and sha512(); md5()'s takes its first digest here.
static std::string
stream_digest(std::istream &stream, const EVP_MD *md, std::size_t iterations, std::size_t buffer_size) noexcept {
    const detail::openssl_ptr<EVP_MD_CTX> context{EVP_MD_CTX_new()};
    std::string                           hash;

    if (context && EVP_DigestInit_ex(context.get(), md, NULL)) {
        std::streamsize   read_length;
        std::vector<char> buffer(buffer_size);
        // A part OpenSSL refuses to digest ends the reading: the parts after it served, the end would be the digest of
        // an input short of that part, returned as the stream's. The answer is read once a part of `buffer_size` octets.
        bool taken = true;
        while (taken && (read_length = stream.read(&buffer[0], static_cast<std::streamsize>(buffer_size)).gcount()) > 0)
            taken = EVP_DigestUpdate(context.get(), buffer.data(), static_cast<std::size_t>(read_length)) == 1;
        unsigned int hash_len = 0;
        hash.resize(EVP_MAX_MD_SIZE);
        // Check the return value: on failure hash_len would be left
        // uninitialized and hash.resize(hash_len) could request a garbage size.
        // Treat failure as an empty hash (fail-closed, matching the empty
        // result returned when the context/init fails above).
        if (taken && EVP_DigestFinal_ex(context.get(), reinterpret_cast<unsigned char *>(hash.data()), &hash_len) == 1) {
            hash.resize(hash_len);
            if (iterations < 2 || rehash(context.get(), hash, iterations - 1))
                return hash;
        }
        hash.clear();
    }
    // OpenSSL refused the context, the digest, a part of the stream, its end or an iteration, and nothing of that stays
    // in the thread's queue (Huly QB-1284). A stream that ends in error is no refusal: what was read is digested, the
    // digest of nothing included.
    detail::openssl_error_drain{}.failed();
    return hash;
}

std::string
crypto::evp(std::istream &stream, const EVP_MD *md) noexcept {
    return stream_digest(stream, md, 1, buffer_size);
}

// The digest `md` of `input`, iterated more than once, into `hash` (sized for it): one context for the first digest
// and its iterations. Refused, nothing of it stays in the thread's queue, and `hash` is emptied: a zero-filled or a
// half-iterated hash would pass for the digest of its input.
static void
iterated(const EVP_MD *md, const std::string &input, std::string &hash, std::size_t iterations) noexcept {
    const detail::openssl_ptr<EVP_MD_CTX> context{EVP_MD_CTX_new()};
    unsigned int                          length = 0;
    if (!context || EVP_DigestInit_ex(context.get(), md, nullptr) != 1 || EVP_DigestUpdate(context.get(), input.data(), input.size()) != 1
        || EVP_DigestFinal_ex(context.get(), reinterpret_cast<unsigned char *>(&hash[0]), &length) != 1
        || !rehash(context.get(), hash, iterations - 1)) {
        detail::openssl_error_drain{}.failed();
        hash.clear();
    }
}

// A one-shot SHA1(), SHA256() or SHA512() answers nullptr when OpenSSL refuses it -- a provider that does not serve the
// digest, an allocation --: nothing of the refusal stays in the thread's queue (Huly QB-1284), and `hash` is emptied,
// as a stream's digest is. 3.3.0 returned it as it stood, zero-filled: the same "digest" for every input.
static void
digested(const unsigned char *done, std::string &hash) noexcept {
    if (!done) {
        detail::openssl_error_drain{}.failed();
        hash.clear();
    }
}

DISABLE_WARNING_PUSH
DISABLE_WARNING_DEPRECATED
// MD5()'s one-shot is OpenSSL's own MD5 on a context of the stack: it fetches nothing and allocates nothing, so each
// iteration keeps it -- 964 instructions an iteration, 1251 on a provider's context (counted, OpenSSL 3.5.7). It has
// nothing to be refused: its only way out with no digest is MD5_Init(), which answers 1 (OpenSSL 3.5, 4.0). Its
// answer is read all the same, once, the last iteration's: null, the hash is emptied like the others'.
/// Returns md5 hash value from input string.
std::string
crypto::md5(const std::string &input, std::size_t iterations) noexcept {
    std::string hash;

    hash.resize(MD5_DIGEST_LENGTH);
    const unsigned char *last =
        MD5(reinterpret_cast<const unsigned char *>(&input[0]), input.size(), reinterpret_cast<unsigned char *>(&hash[0]));

    for (std::size_t c = 1; c < iterations; ++c)
        last = MD5(reinterpret_cast<const unsigned char *>(&hash[0]), hash.size(), reinterpret_cast<unsigned char *>(&hash[0]));

    digested(last, hash);
    return hash;
}

/// Returns md5 hash value from input stream.
std::string
crypto::md5(std::istream &stream, std::size_t iterations) noexcept {
    std::string          hash = stream_digest(stream, EVP_get_digestbyname("MD5"), 1, buffer_size);
    const unsigned char *last = reinterpret_cast<const unsigned char *>(""); // the stream's own digest answered above

    // A digest that was refused is empty, and is not iterated: an iteration writes a whole digest where `hash` starts.
    for (std::size_t c = hash.empty() ? iterations : 1; c < iterations; ++c)
        last = MD5(reinterpret_cast<const unsigned char *>(&hash[0]), hash.size(), reinterpret_cast<unsigned char *>(&hash[0]));

    digested(last, hash);
    return hash;
}
DISABLE_WARNING_POP

/// Returns sha1 hash value from input string.
std::string
crypto::sha1(const std::string &input, std::size_t iterations) noexcept {
    std::string hash;

    hash.resize(SHA_DIGEST_LENGTH);
    if (iterations > 1)
        iterated(EVP_sha1(), input, hash, iterations);
    else
        digested(SHA1(reinterpret_cast<const unsigned char *>(&input[0]), input.size(), reinterpret_cast<unsigned char *>(&hash[0])), hash);

    return hash;
}

/// Returns sha1 hash value from input stream.
std::string
crypto::sha1(std::istream &stream, std::size_t iterations) noexcept {
    return stream_digest(stream, EVP_get_digestbyname("SHA1"), iterations, buffer_size);
}

/// Returns sha256 hash value from input string.
std::string
crypto::sha256(const std::string &input, std::size_t iterations) noexcept {
    std::string hash;

    hash.resize(SHA256_DIGEST_LENGTH);
    if (iterations > 1)
        iterated(EVP_sha256(), input, hash, iterations);
    else
        digested(SHA256(reinterpret_cast<const unsigned char *>(&input[0]), input.size(), reinterpret_cast<unsigned char *>(&hash[0])), hash);

    return hash;
}

/// Returns sha256 hash value from input stream.
std::string
crypto::sha256(std::istream &stream, std::size_t iterations) noexcept {
    return stream_digest(stream, EVP_get_digestbyname("SHA256"), iterations, buffer_size);
}

/// Returns sha512 hash value from input string.
std::string
crypto::sha512(const std::string &input, std::size_t iterations) noexcept {
    std::string hash;

    hash.resize(SHA512_DIGEST_LENGTH);
    if (iterations > 1)
        iterated(EVP_sha512(), input, hash, iterations);
    else
        digested(SHA512(reinterpret_cast<const unsigned char *>(&input[0]), input.size(), reinterpret_cast<unsigned char *>(&hash[0])), hash);

    return hash;
}

/// Returns sha512 hash value from input stream.
std::string
crypto::sha512(std::istream &stream, std::size_t iterations) noexcept {
    return stream_digest(stream, EVP_get_digestbyname("SHA512"), iterations, buffer_size);
}

/// Returns PBKDF2 hash value from the given password
/// Input parameter key_size  number of bytes of the returned key.

/**
 * Returns PBKDF2 derived key from the given password.
 *
 * @param password   The password to derive key from.
 * @param salt       The salt to be used in the algorithm.
 * @param iterations Number of iterations to be used in the algorithm.
 * @param key_size   Number of bytes of the returned key.
 *
 * @return The PBKDF2 derived key.
 */
std::string
crypto::pbkdf2(const std::string &password, const std::string &salt, int iterations, int key_size) noexcept {
    std::string key;
    if (key_size <= 0)
        return key;
    // The password and salt lengths are OpenSSL ints: one past INT_MAX would wrap (Huly QB-973), and
    // this noexcept API reports a failure as an empty key.
    constexpr auto int_max = static_cast<std::size_t>(std::numeric_limits<int>::max());
    if (password.size() > int_max || salt.size() > int_max)
        return key;
    key.resize(static_cast<std::size_t>(key_size));
    // Check the return value: on failure the buffer would be returned
    // uninitialized and silently used as key material.
    if (PKCS5_PBKDF2_HMAC_SHA1(password.c_str(), static_cast<int>(password.size()), reinterpret_cast<const unsigned char *>(salt.c_str()),
                               static_cast<int>(salt.size()), iterations, key_size, reinterpret_cast<unsigned char *>(&key[0]))
        != 1) {
        key.clear();                            // empty result signals failure (noexcept contract)
        detail::openssl_error_drain{}.failed(); // and OpenSSL's entry ("invalid iteration count") does not stay
    }
    return key;
}

// base64 encode (without new line)
std::string
crypto::base64_encode(const unsigned char *data, size_t len) {
    std::string encoded((len + 2) / 3 * 4, '\0');
    base64_encode_into(encoded.data(), data, len); // see base64_encode_into(): no BIO, no int length wrapped
    return encoded;
}
// base64 decode
std::vector<unsigned char>
crypto::base64_decode(const std::string &input) {
    // Empty input decodes to empty output. BIO_read on a zero-length mem buf
    // can report 0/-1, which the failure check below would otherwise treat as
    // an error — short-circuit so the empty round-trip is symmetric with encode.
    if (input.empty())
        return std::vector<unsigned char>{};
    std::vector<unsigned char> decoded(input.size());
    std::size_t                total = 0;
    // Chunk by chunk past INT_MAX (Huly QB-973): see base64_decode_chunk().
    if (!detail::for_each_openssl_chunk(input.size(), [&](std::size_t offset, int length) {
            const int read = base64_decode_chunk(input.data() + offset, length, decoded.data() + total, decoded.size() - total);
            if (read < 0)
                return detail::openssl_error_drain{}.refused();
            total += static_cast<std::size_t>(read);
            return true;
        })) {
        throw std::runtime_error("Error reading BIO");
    }
    decoded.resize(total);
    return decoded;
}
// HMAC-SHA256 en using modern openssl api
std::vector<unsigned char>
crypto::hmac_sha256(const std::vector<unsigned char> &key, const std::string &data) {
    // Récupération de l'algorithme "HMAC"
    const detail::openssl_error_drain  errors;
    const detail::openssl_ptr<EVP_MAC> mac{EVP_MAC_fetch(nullptr, "HMAC", nullptr)};
    if (!mac) {
        throw std::runtime_error(errors.refused("EVP_MAC_fetch failed"));
    }
    const detail::openssl_ptr<EVP_MAC_CTX> ctx{EVP_MAC_CTX_new(mac.get())};
    if (!ctx) {
        throw std::runtime_error(errors.refused("EVP_MAC_CTX_new failed")); // LCOV_EXCL_LINE GCOVR_EXCL_LINE
    }
    // Spécifier l'algorithme de hachage à utiliser : "SHA256"
    OSSL_PARAM params[2];
    params[0] = OSSL_PARAM_construct_utf8_string("digest", const_cast<char *>("SHA256"), 0);
    params[1] = OSSL_PARAM_construct_end();
    if (EVP_MAC_init(ctx.get(), key.data(), key.size(), params) != 1) {
        throw std::runtime_error(errors.refused("EVP_MAC_init failed")); // LCOV_EXCL_LINE GCOVR_EXCL_LINE
    }
    if (EVP_MAC_update(ctx.get(), reinterpret_cast<const unsigned char *>(data.data()), data.size()) != 1) {
        throw std::runtime_error(errors.refused("EVP_MAC_update failed")); // LCOV_EXCL_LINE GCOVR_EXCL_LINE
    }
    size_t                     out_len = 0;
    std::vector<unsigned char> result(EVP_MAX_MD_SIZE); // taille maximale possible
    if (EVP_MAC_final(ctx.get(), result.data(), &out_len, result.size()) != 1) {
        throw std::runtime_error(errors.refused("EVP_MAC_final failed")); // LCOV_EXCL_LINE GCOVR_EXCL_LINE
    }
    result.resize(out_len);
    return result;
}
// SHA256 with std::vector
std::vector<unsigned char>
crypto::sha256(const std::vector<unsigned char> &data) {
    std::vector<unsigned char> digest(SHA256_DIGEST_LENGTH);
    if (!SHA256(data.data(), data.size(), digest.data())) {
        throw std::runtime_error(detail::openssl_error_drain{}.refused("error during compute of SHA256"));
    }
    return digest;
}

// Generate cryptographically secure random string using OpenSSL RAND_bytes
std::string
crypto::generate_secure_random_string(std::size_t len, std::string_view range) {
    if (range.empty()) {
        throw std::invalid_argument("Character range cannot be empty");
    }
    // A single random byte (0..255) cannot uniformly index a set larger than
    // 256. With range.size() > 256 the rejection threshold (256/range_size)*
    // range_size below evaluates to 0, so the do/while rejection loop would
    // spin forever (every byte is >= 0). Reject oversized ranges explicitly.
    if (range.size() > 256) {
        throw std::invalid_argument("Character range must not exceed 256 characters");
    }
    if (len == 0) {
        return "";
    }

    std::string       result(len, '\0');
    const std::size_t range_size = range.size();

    // Generate random bytes using OpenSSL's CSPRNG
    // We generate more bytes than needed to handle bias from modulo operation
    const std::size_t          bytes_needed = len * 2; // Extra for bias correction
    std::vector<unsigned char> random_bytes(bytes_needed);

    // secure_random_fill() hands RAND_bytes' int length a chunk at a time (Huly QB-344).
    if (!secure_random_fill(random_bytes)) {
        throw std::runtime_error("Failed to generate secure random bytes"); // LCOV_EXCL_LINE GCOVR_EXCL_LINE
    }

    // Map random bytes to character range using rejection sampling for uniform distribution
    std::size_t random_idx = 0;
    for (std::size_t i = 0; i < len; ++i) {
        // Use rejection sampling to avoid modulo bias
        // Keep trying until we get a value in the valid range
        unsigned char random_val;
        do {
            if (random_idx >= bytes_needed) {
                // Need more random bytes
                if (!secure_random_fill(random_bytes)) {
                    throw std::runtime_error("Failed to generate additional random bytes"); // LCOV_EXCL_LINE GCOVR_EXCL_LINE
                }
                random_idx = 0;
            }
            random_val = random_bytes[random_idx++];
        } while (random_val >= (256 / range_size) * range_size);

        result[i] = range[random_val % range_size];
    }

    return result;
}

// detail::openssl_error_drain (crypto.h; Huly QB-1284), defined in this file: a unit that compiles it alone links them.

// What a call paid per message does to the thread's queue when OpenSSL refuses it: the ONE place that decides it. The
// queue's oldest entry is the reason -- 3.3.0's choice --, and the queue is left empty.
unsigned long
detail::openssl_error_drain::failed() const noexcept {
    const unsigned long oldest = ERR_peek_error();
    ERR_clear_error();
    return oldest;
}

#if OPENSSL_VERSION_NUMBER >= 0x30300000L
// The entry OpenSSL from 4.1 queues for a tag that does not verify, and no other (crypto.h).
void
detail::openssl_error_drain::refused_tag() const noexcept {
    const unsigned long newest = ERR_peek_last_error();
    // An entry that carries a mark was in the queue before the call -- the program set that mark on it --, so it is
    // never OpenSSL's, and taking it would take the mark: the program's next ERR_pop_to_mark() would then empty its
    // queue. ERR_count_to_mark() counts the entries above the newest mark, all of them when there is none: 0 for an
    // entry that carries one. It is asked only when the newest entry says a refused tag.
    if (ERR_GET_LIB(newest) == ERR_LIB_PROV && ERR_GET_REASON(newest) == PROV_R_BAD_DECRYPT && ERR_count_to_mark() != 0)
        ERR_pop();
}
#endif

// failed() first, which cannot throw and empties the queue: the text is built from the code alone, so an allocation
// refused below leaves neither an entry nor a mark.
std::string
detail::openssl_error_drain::reason(const char *what, const char *name, const char *then) const {
    const unsigned long oldest = failed();
    char                text[256];
    ERR_error_string_n(oldest, text, sizeof(text));
    const std::string_view parts[] = {what, name, then, text};
    std::string            message;
    message.reserve(parts[0].size() + parts[1].size() + parts[2].size() + parts[3].size());
    for (const auto part : parts)
        message.append(part);
    return message;
}

} // namespace qb
