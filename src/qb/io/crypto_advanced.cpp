/**
 * @file qb/io/crypto_advanced.cpp
 * @brief Implementation of advanced cryptographic utilities for the QB IO library
 *
 * This file provides implementations of advanced cryptographic operations such as:
 * - HKDF (HMAC-based Key Derivation Function) per RFC 5869
 * - Argon2 key derivation (password hashing)
 * - Secure token generation and verification
 * - Constant-time comparison algorithms
 * - Password hashing and verification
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

#include <chrono>
#include <ctime>
#include <iomanip>
#include <new>
#include <qb/io/crypto.h>
#include <qb/json.h>
#include <qb/system/parse.h>
#include <random>
#include <sstream>

#ifdef _WIN32
#include <bcrypt.h>
#include <windows.h>
#else
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/kdf.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#endif

// Argon2 library inclusion
#if defined(QB_HAS_ARGON2)
#include <argon2.h>
#endif

namespace qb {

// Implementation of HKDF (HMAC-based Key Derivation Function)
std::vector<unsigned char>
crypto::hkdf(const std::vector<unsigned char> &input_key_material, const std::vector<unsigned char> &salt,
             const std::vector<unsigned char> &info, size_t output_length, DigestAlgorithm digest) {
    // Get the EVP_MD for the chosen digest algorithm
    const EVP_MD *md = get_evp_md(digest);
    if (!md) {
        throw std::runtime_error("Invalid digest algorithm for HKDF");
    }

    // Create output buffer
    std::vector<unsigned char> output(output_length, 0);

    // Extract phase: Use HMAC with salt as key to extract entropy from input
    std::vector<unsigned char> prk;
    if (salt.empty()) {
        // Use a buffer of zeros as salt if none provided (per RFC 5869)
        std::vector<unsigned char> default_salt(EVP_MD_size(md), 0);
        prk = hmac(input_key_material, default_salt, digest);
    } else {
        prk = hmac(input_key_material, salt, digest);
    }

    // Expand phase: Use HMAC with PRK as key to generate output key material
    std::vector<unsigned char> previous;
    std::vector<unsigned char> temp;

    size_t digest_len = EVP_MD_size(md);
    // RFC 5869: L must be <= 255 * HashLen — the block counter is a single
    // byte; beyond 255 blocks it would wrap and silently repeat key stream.
    if (output_length > 255 * digest_len) {
        throw std::runtime_error("HKDF output_length exceeds RFC 5869 limit (255 * HashLen)");
    }
    size_t n = (output_length + digest_len - 1) / digest_len; // Ceiling division

    for (std::size_t i = 1; i <= n; ++i) {
        // T(i) = HMAC-Hash(PRK, T(i-1) | info | i)
        std::vector<unsigned char> data = previous;
        data.insert(data.end(), info.begin(), info.end());
        data.push_back(static_cast<unsigned char>(i));

        temp = hmac(data, prk, digest);

        // Copy to output
        size_t copy_size = std::min(output_length - ((i - 1) * digest_len), digest_len);
        std::copy(temp.begin(), temp.begin() + copy_size, output.begin() + ((i - 1) * digest_len));

        previous = temp;
    }

    return output;
}

// Implementation of Argon2 key derivation
std::vector<unsigned char>
crypto::argon2_kdf(const std::string &password, size_t key_length, const Argon2Params &params, Argon2Variant variant) {
    // Create output buffer
    std::vector<unsigned char> output(key_length, 0);

#if defined(QB_HAS_ARGON2)
    // Determine the variant
    argon2_type type;
    switch (variant) {
        case Argon2Variant::Argon2d:
            type = Argon2_d;
            break;
        case Argon2Variant::Argon2i:
            type = Argon2_i;
            break;
        case Argon2Variant::Argon2id:
        default:
            type = Argon2_id;
            break;
    }

    // Get salt
    std::vector<unsigned char> salt_bytes;
    if (params.salt.empty()) {
        // Generate a random salt if none provided
        salt_bytes = generate_salt(16); // 16-byte salt
    } else {
        salt_bytes.assign(params.salt.begin(), params.salt.end());
    }

    // Run Argon2
    int result = argon2_hash(params.t_cost,      // t_cost (iterations)
                             params.m_cost,      // m_cost (memory in KiB)
                             params.parallelism, // parallelism
                             password.c_str(),   // password
                             password.length(),  // password length
                             salt_bytes.data(),  // salt
                             salt_bytes.size(),  // salt length
                             output.data(),      // output hash
                             output.size(),      // output hash length
                             nullptr,            // encoded (not used)
                             0,                  // encoded length
                             type,               // variant
                             ARGON2_VERSION_13   // version
    );

    if (result != ARGON2_OK) {
        throw std::runtime_error("Argon2 key derivation failed: " + std::string(argon2_error_message(result)));
    }
#else
    (void) variant;
    // Fallback implementation using PBKDF2 with higher iterations when Argon2 is not
    // available
    std::vector<unsigned char> salt_bytes;
    if (params.salt.empty()) {
        // Generate a random salt if none provided
        salt_bytes = generate_salt(16); // 16-byte salt
    } else {
        salt_bytes.assign(params.salt.begin(), params.salt.end());
    }

    // Use higher iteration count as fallback
    int iterations = 100000; // Higher iterations to compensate for weaker memory hardness

    // PKCS5_PBKDF2_HMAC's lengths are ints: checked, never wrapped (Huly QB-973).
    if (PKCS5_PBKDF2_HMAC(password.c_str(), detail::openssl_int_length(password.length(), "PBKDF2 password"), salt_bytes.data(),
                          detail::openssl_int_length(salt_bytes.size(), "PBKDF2 salt"), iterations, EVP_sha256(),
                          detail::openssl_int_length(key_length, "PBKDF2 key length"), output.data())
        != 1) {
        throw std::runtime_error(detail::openssl_error_drain{}.refused("PBKDF2 key derivation failed (Argon2 fallback)"));
    }
#endif

    return output;
}

// Implementation of unified key derivation function
std::vector<unsigned char>
crypto::derive_key(const std::string &password, const std::vector<unsigned char> &salt, size_t key_length, KdfAlgorithm algorithm,
                   int iterations, const Argon2Params &argon2_params) {
    switch (algorithm) {
        case KdfAlgorithm::PBKDF2: {
            // Utiliser PKCS5_PBKDF2_HMAC au lieu de l'API EVP_PKEY
            std::vector<unsigned char> output(key_length, 0);

            // PKCS5_PBKDF2_HMAC's lengths are ints: a key_length past INT_MAX used to wrap and derive
            // only its remainder into a buffer of the full size (Huly QB-973) -- checked now.
            if (PKCS5_PBKDF2_HMAC(password.c_str(), detail::openssl_int_length(password.length(), "PBKDF2 password"), salt.data(),
                                  detail::openssl_int_length(salt.size(), "PBKDF2 salt"), iterations, EVP_sha256(),
                                  detail::openssl_int_length(key_length, "PBKDF2 key length"), output.data())
                != 1) {
                throw std::runtime_error(detail::openssl_error_drain{}.refused("PBKDF2 key derivation failed"));
            }

            return output;
        }
        case KdfAlgorithm::HKDF: {
            // Empty info for this high-level interface
            std::vector<unsigned char> empty_info;

            // Convert password to bytes if it's provided as a string
            std::vector<unsigned char> input_key_material(password.begin(), password.end());

            return hkdf(input_key_material, salt, empty_info, key_length, DigestAlgorithm::SHA256);
        }
        case KdfAlgorithm::Argon2:
        default: {
            // Create a copy of the params that includes the provided salt
            Argon2Params params = argon2_params;
            if (!salt.empty()) {
                params.salt.assign(reinterpret_cast<const char *>(salt.data()), salt.size());
            }

            return argon2_kdf(password, key_length, params, Argon2Variant::Argon2id);
        }
    }
}

// Implementation of secure token generation
std::string
crypto::generate_token(const std::string &payload, const std::vector<unsigned char> &key, qb::duration ttl) {
    using json = qb::json;

    // Create token data
    json token_data;
    token_data["payload"] = payload;

    // Add timestamp and expiration if TTL is provided
    uint64_t now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();

    token_data["iat"] = now; // Issued at

    if (ttl > qb::duration::zero()) {
        token_data["exp"] = now + static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(ttl).count()); // Expiration
    }

    // Generate a random IV
    std::vector<unsigned char> iv = generate_iv(SymmetricAlgorithm::AES_256_GCM);

    // Convert token data to string
    std::string                token_str = token_data.dump();
    std::vector<unsigned char> token_bytes(token_str.begin(), token_str.end());

    // Encrypt the token data
    std::vector<unsigned char> encrypted = encrypt(token_bytes, key, iv, SymmetricAlgorithm::AES_256_GCM);

    // Combine IV and encrypted data
    std::vector<unsigned char> combined;
    combined.insert(combined.end(), iv.begin(), iv.end());
    combined.insert(combined.end(), encrypted.begin(), encrypted.end());

    // Encode to Base64URL
    return base64url_encode(combined);
}

// Implementation of token verification
std::string
crypto::verify_token(const std::string &token, const std::vector<unsigned char> &key) {
    using json = qb::json;

    try {
        // Decode the token from Base64URL
        std::vector<unsigned char> decoded = base64url_decode(token);

        // Extract IV and ciphertext
        if (decoded.size() < 12) { // Minimum size for AES-GCM IV
            return "";
        }

        std::vector<unsigned char> iv(decoded.begin(), decoded.begin() + 12);
        std::vector<unsigned char> ciphertext(decoded.begin() + 12, decoded.end());

        // Decrypt the token
        std::vector<unsigned char> decrypted = decrypt(ciphertext, key, iv, SymmetricAlgorithm::AES_256_GCM);

        if (decrypted.empty()) {
            return ""; // Decryption failed (authentication tag didn't match)
        }

        // Parse the token data
        std::string token_str(decrypted.begin(), decrypted.end());
        json        token_data = json::parse(token_str);

        // Check expiration
        if (token_data.contains("exp")) {
            uint64_t now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();

            if (now > token_data["exp"].get<uint64_t>()) {
                return ""; // Token has expired
            }
        }

        // Return the payload
        return token_data["payload"].get<std::string>();

    } catch (const std::bad_alloc &) {
        throw; // the token was not judged
    } catch (const std::exception &) {
        return ""; // Any other exception results in token rejection
    }
}

// Implementation of Base64URL encoding
std::string
crypto::base64url_encode(const std::vector<unsigned char> &data) {
    // First perform regular base64 encoding
    std::string base64 = base64_encode(data.data(), data.size());

    // Replace '+' with '-', '/' with '_', and remove padding '='
    for (char &c : base64) {
        if (c == '+')
            c = '-';
        else if (c == '/')
            c = '_';
    }

    // Remove padding
    size_t padding_pos = base64.find_last_not_of('=');
    if (padding_pos != std::string::npos) {
        base64.erase(padding_pos + 1);
    }

    return base64;
}

// Implementation of Base64URL decoding
std::vector<unsigned char>
crypto::base64url_decode(const std::string &input) {
    // Convert from Base64URL to standard Base64
    std::string base64 = input;

    // Replace '-' with '+' and '_' with '/'
    for (char &c : base64) {
        if (c == '-')
            c = '+';
        else if (c == '_')
            c = '/';
    }

    // Add padding if necessary
    while (base64.size() % 4 != 0) {
        base64.push_back('=');
    }

    // Perform standard Base64 decoding
    return base64_decode(base64);
}

// Implementation of salt generation
std::vector<unsigned char>
crypto::generate_salt(size_t length) {
    std::vector<unsigned char> salt(length);
    if (!secure_random_fill(salt)) {
        throw std::runtime_error("Failed to generate secure random salt");
    }
    return salt;
}

// Implementation of password hashing
std::string
crypto::hash_password(const std::string &password, Argon2Variant variant) {
#if defined(QB_HAS_ARGON2)
    // Generate a random salt
    std::vector<unsigned char> salt = generate_salt(16);

    // Determine the variant
    argon2_type type;
    switch (variant) {
        case Argon2Variant::Argon2d:
            type = Argon2_d;
            break;
        case Argon2Variant::Argon2i:
            type = Argon2_i;
            break;
        case Argon2Variant::Argon2id:
        default:
            type = Argon2_id;
            break;
    }

    // Set default parameters
    uint32_t t_cost      = 3;       // 3 iterations
    uint32_t m_cost      = 1 << 16; // 64 MiB
    uint32_t parallelism = 1;       // 1 thread

    // Length of the derived hash embedded in the encoded string. argon2_hash
    // requires this to be >= ARGON2_MIN_OUTLEN (4); the previous value of 0 made
    // every call fail with ARGON2_OUTPUT_TOO_SHORT, so hash_password() always
    // threw whenever the build linked Argon2. 32 bytes (256-bit) is the standard.
    const uint32_t hash_len = 32;

    // Size the encoded buffer exactly via argon2_encodedlen() instead of a fixed
    // 128 bytes, so larger parameters cannot silently overflow into a too-small
    // buffer (ARGON2_ENCODING_FAIL).
    const size_t      encoded_len = argon2_encodedlen(t_cost, m_cost, parallelism, static_cast<uint32_t>(salt.size()), hash_len, type);
    std::vector<char> encoded(encoded_len);

    // Hash the password
    int result = argon2_hash(t_cost,            // t_cost (iterations)
                             m_cost,            // m_cost (memory in KiB)
                             parallelism,       // parallelism
                             password.c_str(),  // password
                             password.length(), // password length
                             salt.data(),       // salt
                             salt.size(),       // salt length
                             nullptr,           // raw hash (not retrieved separately)
                             hash_len,          // derived hash length (>= MIN_OUTLEN)
                             encoded.data(),    // encoded hash output
                             encoded_len,       // encoded hash length
                             type,              // variant
                             ARGON2_VERSION_13  // version
    );

    if (result != ARGON2_OK) {
        throw std::runtime_error("Password hashing failed: " + std::string(argon2_error_message(result)));
    }

    return std::string(encoded.data());
#else
    (void) variant;
    // Fallback implementation using PBKDF2-HMAC-SHA256
    std::vector<unsigned char> salt = generate_salt(16);

    // Higher iterations for better security
    int iterations = 100000;
    int key_length = 32; // 256 bits

    // Generate the hash with PBKDF2
    std::vector<unsigned char> hash_bytes(key_length);
    if (PKCS5_PBKDF2_HMAC(password.c_str(), detail::openssl_int_length(password.length(), "PBKDF2 password"), salt.data(),
                          detail::openssl_int_length(salt.size(), "PBKDF2 salt"), iterations, EVP_sha256(), key_length, hash_bytes.data())
        != 1) {
        throw std::runtime_error(detail::openssl_error_drain{}.refused("PBKDF2 password hashing failed (Argon2 fallback)"));
    }

    // Format the hash for storage with algorithm, iterations, salt, and hash
    // Format: $pbkdf2-sha256$i=100000$salt_base64$hash_base64
    std::string salt_base64 = base64_encode(salt.data(), salt.size());
    std::string hash_base64 = base64_encode(hash_bytes.data(), hash_bytes.size());

    // Never through a stream: it keeps a refused allocation to itself, and the hash comes out cut short as if it were
    // whole; it groups the digits of a number as the program's locale does (Huly QB-1284).
    return "$pbkdf2-sha256$i=" + std::to_string(iterations) + "$" + salt_base64 + "$" + hash_base64;
#endif
}

// Implementation of password verification
bool
crypto::verify_password(const std::string &password, const std::string &hash) {
#if defined(QB_HAS_ARGON2)
    // argon2_verify recomputes the hash with the supplied `type` and compares it
    // to the one embedded in the encoded string, so the type MUST match the
    // variant that produced the hash. Hardcoding Argon2_id silently failed to
    // verify Argon2d / Argon2i hashes. Derive the variant from the encoded
    // prefix (check "$argon2id$" before "$argon2i$" — the former is a prefix-
    // superset of the latter).
    argon2_type type = Argon2_id;
    if (hash.rfind("$argon2id$", 0) == 0)
        type = Argon2_id;
    else if (hash.rfind("$argon2i$", 0) == 0)
        type = Argon2_i;
    else if (hash.rfind("$argon2d$", 0) == 0)
        type = Argon2_d;

    int result = argon2_verify(hash.c_str(),      // Encoded hash
                               password.c_str(),  // Password
                               password.length(), // Password length
                               type               // Argon2 variant from the hash
    );
    // With no memory or no thread left the password was not judged: false would refuse the right one (Huly QB-1284).
    if (result == ARGON2_MEMORY_ALLOCATION_ERROR || result == ARGON2_THREAD_FAIL)
        throw std::runtime_error("Password verification failed: " + std::string(argon2_error_message(result)));

    return (result == ARGON2_OK);
#else
    // Fallback implementation for PBKDF2 format
    // Parse the hash string format: $pbkdf2-sha256$i=iterations$salt$hash
    if (hash.substr(0, 14) != "$pbkdf2-sha256") {
        return false; // Unsupported format
    }

    size_t iter_start = hash.find("i=");
    if (iter_start == std::string::npos)
        return false;

    size_t iter_end = hash.find('$', iter_start);
    if (iter_end == std::string::npos)
        return false;

    size_t salt_start = iter_end + 1;
    size_t salt_end   = hash.find('$', salt_start);
    if (salt_end == std::string::npos)
        return false;

    size_t hash_start = salt_end + 1;

    // Parse iterations
    std::string iter_str = hash.substr(iter_start, iter_end - iter_start);
    if (iter_str.substr(0, 2) != "i=")
        return false;
    // The iteration field is the whole numeric token between "i=" and the next
    // '$' delimiter; the surrounding '$' is already stripped. Parse it strictly
    // and treat a non-numeric / out-of-range count as an invalid hash, matching
    // every other malformed-hash path in this function (return false). The old
    // std::stoi threw std::invalid_argument / std::out_of_range straight out of
    // this bool-returning verifier on a hostile hash string.
    auto iterations_opt = qb::to_number<int>(iter_str.substr(2));
    if (!iterations_opt)
        return false;
    int iterations = *iterations_opt;

    // Extract salt and stored hash
    std::string salt_base64        = hash.substr(salt_start, salt_end - salt_start);
    std::string stored_hash_base64 = hash.substr(hash_start);

    std::vector<unsigned char> salt;
    std::vector<unsigned char> stored_hash;

    try {
        salt        = base64_decode(salt_base64);
        stored_hash = base64_decode(stored_hash_base64);
    } catch (const std::bad_alloc &) {
        throw;
    } catch (const std::exception &) {
        // OpenSSL answers an error for a text that is no whole quanta, and for any when it is out of memory: the password was
        // not judged then (Huly QB-1284).
        if (salt_base64.size() % 4 == 0 && stored_hash_base64.size() % 4 == 0)
            throw;
        return false; // Invalid base64 encoding
    }

    // Generate hash with the same parameters
    std::vector<unsigned char> computed_hash(stored_hash.size());
    constexpr auto             int_max = static_cast<std::size_t>(std::numeric_limits<int>::max());
    if (password.length() > int_max || salt.size() > int_max || stored_hash.size() > int_max) {
        return false; // an OpenSSL int length would wrap (Huly QB-973): not a verifiable hash
    }
    if (iterations < 1 || stored_hash.empty())
        return false; // nothing PBKDF2 derives
    if (PKCS5_PBKDF2_HMAC(password.c_str(), static_cast<int>(password.length()), salt.data(), static_cast<int>(salt.size()), iterations,
                          EVP_sha256(), static_cast<int>(stored_hash.size()), computed_hash.data())
        != 1) {
        throw std::runtime_error(detail::openssl_error_drain{}.refused("PBKDF2 password verification failed (Argon2 fallback)"));
    }

    // Compare in constant time
    return constant_time_compare(computed_hash, stored_hash);
#endif
}

// Implementation of unique IV generation
std::vector<unsigned char>
crypto::generate_unique_iv(size_t size) {
    // Create output buffer
    std::vector<unsigned char> iv(size);

    // Fill most of the IV with random data
    if (!secure_random_fill(iv)) {
        throw std::runtime_error("Failed to generate secure random IV");
    }

    // Use the last 8 bytes for timestamp and counter to ensure uniqueness
    if (size >= 8) {
        // Get current time
        uint64_t timestamp = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();

        // Use static counter for additional uniqueness
        static std::atomic<uint32_t> counter(0);
        uint32_t                     current_count = counter.fetch_add(1, std::memory_order_relaxed);

        // Combine timestamp and counter
        uint64_t unique_value = (timestamp << 32) | current_count;

        // XOR the last 8 bytes with the unique value
        for (std::size_t i = 0; i < 8 && i < size; ++i) {
            iv[size - i - 1] ^= (unique_value >> (i * 8)) & 0xFF;
        }
    }

    return iv;
}

// Implementation of authenticated encryption with metadata
std::string
crypto::encrypt_with_metadata(const std::vector<unsigned char> &plaintext, const std::vector<unsigned char> &key, const std::string &metadata,
                              SymmetricAlgorithm algorithm) {
    using json = qb::json;

    try {
        // Generate a unique IV
        std::vector<unsigned char> iv = generate_unique_iv(12); // 12 bytes for GCM

        // Convert metadata to bytes
        std::vector<unsigned char> metadata_bytes(metadata.begin(), metadata.end());

        // Encrypt the plaintext with metadata as AAD
        std::vector<unsigned char> ciphertext = encrypt(plaintext, key, iv, algorithm, metadata_bytes);

        // Create the output structure
        json output;
        output["iv"]         = base64_encode(iv.data(), iv.size());
        output["ciphertext"] = base64_encode(ciphertext.data(), ciphertext.size());
        output["metadata"]   = metadata;
        output["alg"]        = static_cast<int>(algorithm);

        return output.dump();

    } catch (const std::bad_alloc &) {
        throw;
    } catch (const std::exception &e) {
        throw std::runtime_error("Encryption with metadata failed: " + std::string(e.what()));
    }
}

// Implementation of authenticated decryption with metadata verification
std::optional<std::pair<std::vector<unsigned char>, std::string>>
crypto::decrypt_with_metadata(const std::string &ciphertext, const std::vector<unsigned char> &key, SymmetricAlgorithm algorithm) {
    using json = qb::json;

    try {
        // Parse the input JSON
        json input = json::parse(ciphertext);

        // Extract the components
        std::vector<unsigned char> iv             = base64_decode(input["iv"].get<std::string>());
        std::vector<unsigned char> encrypted_data = base64_decode(input["ciphertext"].get<std::string>());
        std::string                metadata       = input["metadata"].get<std::string>();

        // Algorithm is authoritatively the caller-supplied one. The "alg" field
        // lives in the unauthenticated JSON envelope (only "metadata" is bound as
        // AAD), so an attacker can flip it — e.g. to an unauthenticated mode like
        // CBC — and bypass integrity. Never let the ciphertext dictate the
        // algorithm: reject on mismatch instead of switching.
        if (input.contains("alg")) {
            SymmetricAlgorithm stored_alg = static_cast<SymmetricAlgorithm>(input["alg"].get<int>());
            if (stored_alg != algorithm) {
                return std::nullopt; // envelope algorithm disagrees with expected
            }
        }

        // Convert metadata to bytes
        std::vector<unsigned char> metadata_bytes(metadata.begin(), metadata.end());

        // Decrypt the data with metadata as AAD. std::nullopt is an authentication failure; an empty
        // plaintext is a valid envelope (Huly QB-346) -- decrypt() returns an empty vector for both.
        auto plaintext = decrypt_authenticated(encrypted_data, key, iv, algorithm, metadata_bytes);
        if (!plaintext) {
            return std::nullopt; // Authentication failed
        }

        return std::make_pair(std::move(*plaintext), std::move(metadata));

    } catch (const std::bad_alloc &) {
        throw; // the envelope was not judged
    } catch (const std::exception &) {
        return std::nullopt; // Any other exception results in decryption failure
    }
}

} // namespace qb
