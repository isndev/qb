/**
 * @file qb/io/crypto_jwt.cpp
 * @brief Implementation of JWT (JSON Web Token) functionality
 *
 * This file implements the JWT functions defined in crypto_jwt.h.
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
 */

#include <qb/io/crypto_jwt.h>
#include <qb/json.h>
#include <qb/system/parse.h>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>

#include <openssl/bn.h>
#include <openssl/ecdsa.h>

namespace qb {

namespace {

// The buffer i2d_ECDSA_SIG allocates, freed with OPENSSL_free -- a macro, so it gets its own deleter.
struct der_free {
    void
    operator()(unsigned char *p) const noexcept {
        OPENSSL_free(p);
    }
};
using der_owner = std::unique_ptr<unsigned char, der_free>;

// --- JOSE ECDSA signature encoding (RFC 7518 §3.4) -------------------------
// `crypto::ec_sign`/`ec_verify` speak OpenSSL's native ASN.1 DER ECDSA-Sig-Value
// (variable length). JWS mandates the fixed-size big-endian concatenation R‖S,
// each coordinate padded to the curve's byte length. These helpers bridge the
// two so qb's ES* tokens interoperate with every standards-compliant verifier
// (and vice-versa). They return an empty vector on any malformed input, which
// the callers turn into a signing error / a failed verification (fail-closed).

// Fixed coordinate byte length per JWS ES* algorithm (RFC 7518 §3.4):
// ES256 → P-256 (32), ES384 → P-384 (48), ES512 → P-521 (66, 521 bits rounded up).
std::size_t
es_coordinate_length(jwt::Algorithm alg) noexcept {
    switch (alg) {
        case jwt::Algorithm::ES256:
            return 32;
        case jwt::Algorithm::ES384:
            return 48;
        case jwt::Algorithm::ES512:
            return 66;
        default:
            return 0;
    }
}

// DER ECDSA-Sig-Value → raw R‖S (2 * coord_len bytes). Empty on parse failure or
// if a coordinate does not fit in coord_len.
std::vector<unsigned char>
ecdsa_der_to_raw(const std::vector<unsigned char> &der, std::size_t coord_len) {
    if (coord_len == 0 || der.empty())
        return {};
    // d2i takes a long, the BIGNUM calls an int; coord_len is at most 66 (es_coordinate_length) and a
    // DER signature a few bytes more, so neither length can wrap.
    const unsigned char                 *p = der.data();
    const detail::openssl_ptr<ECDSA_SIG> sig{d2i_ECDSA_SIG(nullptr, &p, static_cast<long>(der.size()))};
    if (!sig) {
        detail::openssl_error_drain{}.failed(); // what OpenSSL queued for a DER it refuses does not stay
        return {};
    }
    const BIGNUM *r = nullptr;
    const BIGNUM *s = nullptr;
    ECDSA_SIG_get0(sig.get(), &r, &s);
    std::vector<unsigned char> raw(2 * coord_len, 0); // may throw: `sig` is owned (Huly QB-345)
    const bool                 ok = r && s && BN_bn2binpad(r, raw.data(), static_cast<int>(coord_len)) == static_cast<int>(coord_len)
                                    && BN_bn2binpad(s, raw.data() + coord_len, static_cast<int>(coord_len)) == static_cast<int>(coord_len);
    if (!ok) {
        detail::openssl_error_drain{}.failed();
        return {};
    }
    return raw;
}

// Raw R‖S (must be exactly 2 * coord_len bytes) → DER ECDSA-Sig-Value. Empty on
// a length mismatch or an encoding failure (rejects a malformed wire signature).
std::vector<unsigned char>
ecdsa_raw_to_der(const std::vector<unsigned char> &raw, std::size_t coord_len) {
    if (coord_len == 0 || raw.size() != 2 * coord_len)
        return {};
    const detail::openssl_error_drain    errors; // an allocation OpenSSL refuses below leaves no entry
    const detail::openssl_ptr<ECDSA_SIG> sig{ECDSA_SIG_new()};
    if (!sig) {
        errors.failed();
        return {};
    }
    detail::openssl_ptr<BIGNUM> r{BN_bin2bn(raw.data(), static_cast<int>(coord_len), nullptr)};
    detail::openssl_ptr<BIGNUM> s{BN_bin2bn(raw.data() + coord_len, static_cast<int>(coord_len), nullptr)};
    if (!r || !s || ECDSA_SIG_set0(sig.get(), r.get(), s.get()) != 1) { // set0 takes ownership of r,s only on success
        errors.failed();
        return {};
    }
    (void) r.release(); // owned by `sig` from here
    (void) s.release();
    unsigned char  *der_bytes = nullptr; // i2d allocates
    const int       der_len   = i2d_ECDSA_SIG(sig.get(), &der_bytes);
    const der_owner der{der_bytes}; // the copy below may throw (Huly QB-345)
    if (der_len <= 0) {
        errors.failed();
        return {};
    }
    return std::vector<unsigned char>(der.get(), der.get() + der_len);
}

// The compact serialization's three segments (RFC 7515 §7.1): exactly two '.', none of the three
// empty. The former std::getline split dropped a final empty field, so a valid token with one more '.'
// still split into three parts and VERIFIED -- the bytes its signature covers were unchanged -- and an
// empty header or payload reached the decoders instead of this check (Huly QB-349).
std::optional<std::array<std::string, 3>>
split_compact(const std::string &token) {
    const std::size_t first  = token.find('.');
    const std::size_t second = first == std::string::npos ? std::string::npos : token.find('.', first + 1);
    if (second == std::string::npos || token.find('.', second + 1) != std::string::npos)
        return std::nullopt;
    if (first == 0 || second == first + 1 || second + 1 == token.size())
        return std::nullopt;
    return std::array<std::string, 3>{token.substr(0, first), token.substr(first + 1, second - first - 1), token.substr(second + 1)};
}

} // namespace

// Convert base64url to standard base64
std::string
base64url_to_base64(const std::string &base64url) {
    std::string base64 = base64url;

    // Replace URL-safe characters with standard Base64 characters
    std::replace(base64.begin(), base64.end(), '-', '+');
    std::replace(base64.begin(), base64.end(), '_', '/');

    // Add padding if needed
    switch (base64.length() % 4) {
        case 0:
            break; // No padding needed
        case 2:
            base64.append("==");
            break; // Add two padding characters
        case 3:
            base64.append("=");
            break; // Add one padding character
        default:
            throw std::runtime_error("Invalid base64url string");
    }

    return base64;
}

// Convert standard base64 to base64url
std::string
base64_to_base64url(const std::string &base64) {
    std::string base64url = base64;

    // Replace standard Base64 characters with URL-safe characters
    std::replace(base64url.begin(), base64url.end(), '+', '-');
    std::replace(base64url.begin(), base64url.end(), '/', '_');

    // Remove padding
    size_t pad_pos = base64url.find_first_of('=');
    if (pad_pos != std::string::npos) {
        base64url.erase(pad_pos);
    }

    return base64url;
}

std::vector<unsigned char>
jwt::sign_data(const std::string &data, const CreateOptions &options) {
    // Convert string key to bytes for HMAC algorithms
    std::vector<unsigned char> key_bytes;
    if (options.algorithm == Algorithm::HS256 || options.algorithm == Algorithm::HS384 || options.algorithm == Algorithm::HS512) {
        key_bytes.assign(options.key.begin(), options.key.end());
    }

    std::vector<unsigned char> data_bytes(data.begin(), data.end());

    // Sign based on algorithm
    switch (options.algorithm) {
        case Algorithm::HS256:
        case Algorithm::HS384:
        case Algorithm::HS512:
            return crypto::hmac(data_bytes, key_bytes, get_digest_algorithm(options.algorithm));

        case Algorithm::RS256:
        case Algorithm::RS384:
        case Algorithm::RS512:
            return crypto::rsa_sign(data_bytes, options.key, get_digest_algorithm(options.algorithm));

        case Algorithm::ES256:
        case Algorithm::ES384:
        case Algorithm::ES512: {
            // ec_sign returns ASN.1 DER ECDSA-Sig-Value; JWS requires fixed-size
            // raw R‖S (RFC 7518 §3.4). Convert so the token verifies elsewhere.
            const auto der = crypto::ec_sign(data_bytes, options.key, get_digest_algorithm(options.algorithm));
            auto       raw = ecdsa_der_to_raw(der, es_coordinate_length(options.algorithm));
            if (raw.empty())
                throw std::runtime_error("Failed to encode ECDSA signature to JOSE (R‖S) format");
            return raw;
        }

        case Algorithm::EdDSA:
            return crypto::ed25519_sign(data_bytes, options.key);

        default:
            throw std::runtime_error("Unsupported algorithm");
    }
}

bool
jwt::verify_signature(const std::string &data, const std::vector<unsigned char> &signature, const VerifyOptions &options) {
    // Convert string key to bytes for HMAC algorithms
    std::vector<unsigned char> key_bytes;
    if (options.algorithm == Algorithm::HS256 || options.algorithm == Algorithm::HS384 || options.algorithm == Algorithm::HS512) {
        key_bytes.assign(options.key.begin(), options.key.end());
    }

    std::vector<unsigned char> data_bytes(data.begin(), data.end());

    // Verify based on algorithm
    switch (options.algorithm) {
        case Algorithm::HS256:
        case Algorithm::HS384:
        case Algorithm::HS512: {
            auto expected = crypto::hmac(data_bytes, key_bytes, get_digest_algorithm(options.algorithm));
            return crypto::constant_time_compare(signature, expected);
        }

        case Algorithm::RS256:
        case Algorithm::RS384:
        case Algorithm::RS512:
            return crypto::rsa_verify(data_bytes, signature, options.key, get_digest_algorithm(options.algorithm));

        case Algorithm::ES256:
        case Algorithm::ES384:
        case Algorithm::ES512: {
            // JWS carries the signature as raw R‖S (RFC 7518 §3.4); ec_verify
            // expects ASN.1 DER. A wrong-length / malformed value converts to an
            // empty DER and fails closed.
            const auto der = ecdsa_raw_to_der(signature, es_coordinate_length(options.algorithm));
            if (der.empty())
                return false;
            return crypto::ec_verify(data_bytes, der, options.key, get_digest_algorithm(options.algorithm));
        }

        case Algorithm::EdDSA:
            return crypto::ed25519_verify(data_bytes, signature, options.key);

        default:
            return false;
    }
}

crypto::DigestAlgorithm
jwt::get_digest_algorithm(Algorithm algorithm) {
    switch (algorithm) {
        case Algorithm::HS256:
        case Algorithm::RS256:
        case Algorithm::ES256:
            return crypto::DigestAlgorithm::SHA256;

        case Algorithm::HS384:
        case Algorithm::RS384:
        case Algorithm::ES384:
            return crypto::DigestAlgorithm::SHA384;

        case Algorithm::HS512:
        case Algorithm::RS512:
        case Algorithm::ES512:
            return crypto::DigestAlgorithm::SHA512;

        case Algorithm::EdDSA:
            // EdDSA doesn't use a separate digest algorithm in the same way
            return crypto::DigestAlgorithm::SHA512; // Default for internal use

        default:
            return crypto::DigestAlgorithm::SHA256;
    }
}

int64_t
jwt::current_timestamp() {
    return static_cast<int64_t>(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

std::string
jwt::algorithm_to_string(Algorithm algorithm) {
    switch (algorithm) {
        case Algorithm::HS256:
            return "HS256";
        case Algorithm::HS384:
            return "HS384";
        case Algorithm::HS512:
            return "HS512";
        case Algorithm::RS256:
            return "RS256";
        case Algorithm::RS384:
            return "RS384";
        case Algorithm::RS512:
            return "RS512";
        case Algorithm::ES256:
            return "ES256";
        case Algorithm::ES384:
            return "ES384";
        case Algorithm::ES512:
            return "ES512";
        case Algorithm::EdDSA:
            return "EdDSA";
        default:
            return "unknown";
    }
}

std::optional<jwt::Algorithm>
jwt::algorithm_from_string(const std::string &algorithm_str) {
    if (algorithm_str == "HS256")
        return Algorithm::HS256;
    if (algorithm_str == "HS384")
        return Algorithm::HS384;
    if (algorithm_str == "HS512")
        return Algorithm::HS512;
    if (algorithm_str == "RS256")
        return Algorithm::RS256;
    if (algorithm_str == "RS384")
        return Algorithm::RS384;
    if (algorithm_str == "RS512")
        return Algorithm::RS512;
    if (algorithm_str == "ES256")
        return Algorithm::ES256;
    if (algorithm_str == "ES384")
        return Algorithm::ES384;
    if (algorithm_str == "ES512")
        return Algorithm::ES512;
    if (algorithm_str == "EdDSA")
        return Algorithm::EdDSA;

    return std::nullopt;
}

std::string
jwt::create(const std::map<std::string, std::string> &payload, const CreateOptions &options) {
    // Create header
    json header_json;
    header_json["alg"] = algorithm_to_string(options.algorithm);

    if (options.type.has_value()) {
        header_json["typ"] = options.type.value();
    }

    if (options.content_type.has_value()) {
        header_json["cty"] = options.content_type.value();
    }

    if (options.key_id.has_value()) {
        header_json["kid"] = options.key_id.value();
    }

    // Add any additional header claims
    for (const auto &[key, value] : options.header_claims) {
        header_json[key] = value;
    }

    // Create payload
    json payload_json;
    for (const auto &[key, value] : payload) {
        payload_json[key] = value;
    }

    // Base64Url encode header and payload
    std::string header_str  = header_json.dump();
    std::string payload_str = payload_json.dump();

    std::string header_b64 = base64_to_base64url(crypto::base64::encode(header_str));

    std::string payload_b64 = base64_to_base64url(crypto::base64::encode(payload_str));

    // Create signature
    std::string signature_data = header_b64 + "." + payload_b64;
    auto        signature      = sign_data(signature_data, options);

    // Base64Url encode signature
    std::string signature_b64 = base64_to_base64url(crypto::base64::encode(std::string(signature.begin(), signature.end())));

    // Combine to create JWT
    return header_b64 + "." + payload_b64 + "." + signature_b64;
}

std::string
jwt::create_token(const std::map<std::string, std::string> &payload, const std::string &issuer, const std::string &subject,
                  const std::string &audience, std::chrono::seconds expires_in, std::chrono::seconds not_before, const std::string &jti,
                  const CreateOptions &options) {
    // Start with custom payload
    std::map<std::string, std::string> token_payload = payload;

    // Add standard claims
    int64_t current_time = current_timestamp();

    // Issued at
    token_payload["iat"] = std::to_string(current_time);

    // Expiration time
    if (expires_in.count() > 0) {
        token_payload["exp"] = std::to_string(current_time + expires_in.count());
    }

    // Not before
    if (not_before.count() > 0) {
        token_payload["nbf"] = std::to_string(current_time + not_before.count());
    }

    // Issuer
    if (!issuer.empty()) {
        token_payload["iss"] = issuer;
    }

    // Subject
    if (!subject.empty()) {
        token_payload["sub"] = subject;
    }

    // Audience
    if (!audience.empty()) {
        token_payload["aud"] = audience;
    }

    // JWT ID
    if (!jti.empty()) {
        token_payload["jti"] = jti;
    }

    return create(token_payload, options);
}

jwt::TokenParts
jwt::decode(const std::string &token) {
    // JWT has exactly 3 non-empty parts: header, payload, signature
    const auto split = split_compact(token);
    if (!split) {
        throw std::runtime_error("Invalid JWT format");
    }
    const auto &parts = *split;

    TokenParts token_parts;

    // Decode header
    try {
        std::string header_b64 = base64url_to_base64(parts[0]);
        token_parts.header     = crypto::base64::decode(header_b64);
    } catch (const std::exception &) {
        throw std::runtime_error("Invalid JWT header encoding");
    }

    // Decode payload
    try {
        std::string payload_b64 = base64url_to_base64(parts[1]);
        token_parts.payload     = crypto::base64::decode(payload_b64);
    } catch (const std::exception &) {
        throw std::runtime_error("Invalid JWT payload encoding");
    }

    // Store signature (still base64url encoded)
    token_parts.signature = parts[2];

    return token_parts;
}

jwt::ValidationResult
jwt::verify(const std::string &token, const VerifyOptions &options) {
    try {
        // JWT has exactly 3 non-empty parts: header, payload, signature
        const auto split = split_compact(token);
        if (!split) {
            return ValidationResult(ValidationError::INVALID_FORMAT);
        }
        const auto &parts = *split;

        // Keep the raw encoded parts for signature verification
        std::string header_b64url    = parts[0];
        std::string payload_b64url   = parts[1];
        std::string signature_b64url = parts[2];

        // Decode header
        std::string header_b64 = base64url_to_base64(header_b64url);
        std::string header_str;
        try {
            header_str = crypto::base64::decode(header_b64);
        } catch (const std::exception &) {
            return ValidationResult(ValidationError::INVALID_FORMAT);
        }

        // Parse header
        json header_json;
        try {
            header_json = json::parse(header_str);
        } catch (const std::exception &) {
            return ValidationResult(ValidationError::INVALID_FORMAT);
        }

        // Verify algorithm
        if (!header_json.contains("alg")) {
            return ValidationResult(ValidationError::INVALID_FORMAT);
        }

        std::string alg_str = header_json["alg"].get<std::string>();
        auto        alg     = algorithm_from_string(alg_str);

        if (!alg.has_value() || alg.value() != options.algorithm) {
            return ValidationResult(ValidationError::INVALID_SIGNATURE);
        }

        // Decode payload
        std::string payload_b64 = base64url_to_base64(payload_b64url);
        std::string payload_str;
        try {
            payload_str = crypto::base64::decode(payload_b64);
        } catch (const std::exception &) {
            return ValidationResult(ValidationError::INVALID_FORMAT);
        }

        // Parse payload
        json payload_json;
        try {
            payload_json = json::parse(payload_str);
        } catch (const std::exception &) {
            return ValidationResult(ValidationError::INVALID_FORMAT);
        }

        // Verify signature
        std::string signature_data = header_b64url + "." + payload_b64url;
        std::string signature_b64  = base64url_to_base64(signature_b64url);
        std::string signature_str;

        try {
            signature_str = crypto::base64::decode(signature_b64);
        } catch (const std::exception &) {
            return ValidationResult(ValidationError::INVALID_FORMAT);
        }

        std::vector<unsigned char> signature(signature_str.begin(), signature_str.end());

        if (!verify_signature(signature_data, signature, options)) {
            return ValidationResult(ValidationError::INVALID_SIGNATURE);
        }

        // Get current time
        int64_t current_time = current_timestamp();
        int64_t skew         = options.clock_skew.count();

        // Verify expiration time.
        // Keep the +/- skew arithmetic on current_time (a bounded wall-clock
        // value), never on the token-supplied claim: `exp + skew` overflows
        // int64 (signed UB) for extreme claim values.
        // RFC 7519 defines exp/nbf as NumericDate (a JSON number), but this
        // library's own create_token stringifies them. Accept both a JSON
        // number and a numeric string so a standards-compliant external token
        // is not rejected, and fail closed (INVALID_FORMAT) on a non-numeric or
        // malformed value instead of relying on a thrown exception.
        const auto read_numeric_date = [](const nlohmann::json &v, int64_t &out) -> bool {
            // UNSIGNED first: nlohmann's is_number_integer() is true for an unsigned value too, and
            // nlohmann stores every non-negative literal as unsigned. Read as int64, 18446744073709551615
            // became -1 and a far-future nbf passed as long past (Huly QB-348); a value past INT64_MAX
            // is not a NumericDate this clock can compare -- fail closed.
            if (v.is_number_unsigned()) {
                const auto value = v.get<uint64_t>();
                if (value > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
                    return false;
                out = static_cast<int64_t>(value);
                return true;
            }
            if (v.is_number_integer()) {
                out = v.get<int64_t>();
                return true;
            }
            if (v.is_number_float()) {
                const double d = v.get<double>();
                // static_cast<int64_t>(double) is UB for NaN / inf / out-of-range
                // ([conv.fpint]); on aarch64 it saturates to INT64_MAX, which would
                // make an `exp` comparison pass (silent expiration bypass). Fail
                // closed on anything not exactly representable as int64. 2^63 is
                // exact as double; [-2^63, 2^63) is the safe cast range.
                if (!std::isfinite(d) || d < -9223372036854775808.0 || d >= 9223372036854775808.0)
                    return false;
                out = static_cast<int64_t>(d);
                return true;
            }
            if (v.is_string()) {
                const std::string s        = v.get<std::string>();
                std::size_t       consumed = 0;
                const auto        parsed   = qb::to_number_prefix<int64_t>(s, &consumed);
                if (!parsed)
                    return false;
                out = *parsed;
                return consumed == s.size();
            }
            return false;
        };

        if (options.verify_expiration && payload_json.contains("exp")) {
            int64_t exp = 0;
            if (!read_numeric_date(payload_json["exp"], exp))
                return ValidationResult(ValidationError::INVALID_FORMAT);
            if (current_time - skew > exp) {
                return ValidationResult(ValidationError::TOKEN_EXPIRED);
            }
        }

        // Verify not before time (same overflow-safe form as above).
        if (options.verify_not_before && payload_json.contains("nbf")) {
            int64_t nbf = 0;
            if (!read_numeric_date(payload_json["nbf"], nbf))
                return ValidationResult(ValidationError::INVALID_FORMAT);
            if (current_time + skew < nbf) {
                return ValidationResult(ValidationError::TOKEN_NOT_ACTIVE);
            }
        }

        // Verify issuer
        if (options.verify_issuer && options.issuer.has_value()) {
            if (!payload_json.contains("iss") || payload_json["iss"].get<std::string>() != options.issuer.value()) {
                return ValidationResult(ValidationError::INVALID_ISSUER);
            }
        }

        // Verify audience. RFC 7519: `aud` may be a single string OR an array of strings
        // (match if any element equals the expected audience).
        if (options.verify_audience && options.audience.has_value()) {
            bool aud_ok = false;
            if (payload_json.contains("aud")) {
                const auto &aud = payload_json["aud"];
                if (aud.is_string()) {
                    aud_ok = (aud.get<std::string>() == options.audience.value());
                } else if (aud.is_array()) {
                    for (const auto &entry : aud) {
                        if (entry.is_string() && entry.get<std::string>() == options.audience.value()) {
                            aud_ok = true;
                            break;
                        }
                    }
                }
            }
            if (!aud_ok) {
                return ValidationResult(ValidationError::INVALID_AUDIENCE);
            }
        }

        // Verify subject
        if (options.verify_subject && options.subject.has_value()) {
            if (!payload_json.contains("sub") || payload_json["sub"].get<std::string>() != options.subject.value()) {
                return ValidationResult(ValidationError::INVALID_SUBJECT);
            }
        }

        // Verify JWT ID
        if (options.verify_jti && options.jti.has_value()) {
            if (!payload_json.contains("jti") || payload_json["jti"].get<std::string>() != options.jti.value()) {
                return ValidationResult(ValidationError::CLAIM_MISMATCH);
            }
        }

        // Verify required claims
        for (const auto &[claim_name, claim_value] : options.required_claims) {
            if (!payload_json.contains(claim_name) || payload_json[claim_name].get<std::string>() != claim_value) {
                return ValidationResult(ValidationError::CLAIM_MISMATCH);
            }
        }

        // Extract payload as map. A claim may legitimately be a non-string JSON
        // value (RFC 7519 NumericDate exp/nbf/iat are numbers, and custom claims
        // may be numbers/bools/objects). get<std::string>() throws on those and
        // would fail an otherwise valid, correctly-signed token as INVALID_FORMAT.
        // Serialize non-string claims to their JSON text instead.
        ValidationResult result;
        for (const auto &[key, value] : payload_json.items()) {
            result.payload[key] = value.is_string() ? value.get<std::string>() : value.dump();
        }

        return result;

    } catch (const std::exception &) {
        return ValidationResult(ValidationError::INVALID_FORMAT);
    }
}

} // namespace qb