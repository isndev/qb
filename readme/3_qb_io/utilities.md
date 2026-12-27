# qb-io utilities

> **Audience:** Adopter · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported) — 90fa721f

Beyond sockets and the event loop, `qb-io` ships a set of batteries — cryptography and JWT, compression, URI parsing, executable-relative resource resolution, synchronous file wrappers, console output and JSON — usable on their own without the actor runtime. Every one of them runs on the thread that calls it, which is the thread the rest of this page keeps coming back to.

**Prerequisites:** [qb-io overview](./README.md) — **See also:** [Foundations](../0_foundations/README.md) · [The async runtime](./async_system.md) · [What has no coroutine form](./gaps.md) · [Protocols](./protocols.md)

---

## Summary

These are the facilities that need `qb::io` linked, an optional third-party library, or both. Every entry point demonstrated on this page is *declared* in a header and *defined* in a compiled translation unit that ships inside the `qb::io` library (`src/qb/io/{crypto*.cpp,compression.cpp,uri.cpp,system/file.cpp,json.cpp,logger.cpp}`), so using it means linking `qb::io` — and, for crypto and compression, the OpenSSL or zlib dependency too. (A few members *are* header-only inline and link nothing extra: the `compress`/`uncompress` templates over a caller-supplied output type, `uri`'s component accessors and its iterator-pair `encode`/`decode`, and `crypto::random_generator` / `generate_random_string`. They are the exception, not the shape of the page.) Two slices are additionally gated on optional libraries resolved at configure time:

| Slice | Header | Namespace | Build gate |
|---|---|---|---|
| Crypto + JWT | `qb/io/crypto.h`, `qb/io/crypto_jwt.h` | `qb::crypto`, `qb::jwt` | OpenSSL (`QB_WITH_SSL`) — **per member** in `crypto.h`, whole-header (`#error`) in `crypto_jwt.h`; see below |
| Compression | `qb/io/compression.h` | `qb::compression`, `qb::gzip`, `qb::deflate` | zlib (`QB_WITH_COMPRESSION`); zstd / brotli opt-in (`QB_WITH_ZSTD` / `QB_WITH_BROTLI`, 3.3) |
| URI | `qb/io/uri.h` | `qb::io` | always |
| Executable location / files | `qb/io/system/file.h` | `qb::io::sys` | always |
| Console output and logging | `qb/io.h` | `qb::io`, `qb::io::log` | `cout`/`cerr` always; the `QB_LOG_*` file backend on `QB_WITH_LOGGING` |
| JSON | `qb/json.h` | `qb` (via `nlohmann`) | always — but `nlohmann/json` is an **external** dependency, not vendored |

**The framework vocabulary is one tier down, not here.** `qb::duration` / `mono_time` / `wall_time` and the civil types, `qb::string<N>`, the hash maps, `qb::to_number`, `qb::endian` and `qb::uuid` sit *below* `qb-io` — they are header-only, depend on nothing, and are needed to read this page. Each is owned by a [Foundations](../0_foundations/README.md) page:

| Looking for | Page |
|---|---|
| `qb::duration`, `qb::mono_time`, `qb::wall_time`, `qb::date`, `ScopedTimer` | [The time vocabulary](../0_foundations/time.md) |
| `qb::string<N>`, `qb::unordered_map`, `qb::icase_unordered_map` | [Containers](../0_foundations/containers.md) |
| `qb::to_number`, `qb::endian`, `qb::uuid` | [Encoding and conversion](../0_foundations/encoding.md) |
| `qb::allocator::pipe<char>` — the buffer every slice below writes into | [The pipe](../0_foundations/buffers.md) |

`QB_WITH_SSL` and `QB_WITH_COMPRESSION` are user-facing build requests; they resolve to the compile-time defines `QB_HAS_SSL` and `QB_HAS_COMPRESSION` once the dependency is found. If the dependency is absent, the request is forced off — and the three headers then behave **differently**, which matters when you write a build-portable feature gate. `compression.h` and `crypto_jwt.h` `#error` on include (`"missing Z Library"`, `"qb::jwt requires OpenSSL (build qb with QB_WITH_SSL=ON)"`). `crypto.h` does **not**: it used to, and that gated the whole file including the plain-C++ hex codec a cleartext qbm-pgsql build needs, so the gate is now per member — `class crypto` still exists and still declares everything that needs no OpenSSL, while every OpenSSL-backed member is removed from the class. A no-SSL build therefore fails at the **call site** (`no member named 'md5' in 'qb::crypto'`), not at the include. _(`qb/src/qb/io/crypto.h:33-44`, `qb/src/qb/io/crypto_jwt.h:36-38`, `qb/src/qb/io/compression.h:40-42`.)_

---

## Cryptography (`qb::crypto`)

`qb::crypto` is a static toolbox: every entry point is a static member of `class crypto` (it is a class in namespace `qb`, not a namespace — `using namespace qb::crypto;` does not compile). **Almost** everything documented below is OpenSSL-backed and needs `QB_WITH_SSL` → `QB_HAS_SSL`; those members are removed from the class in a no-SSL build, so the failure lands at the call site rather than at the include.

What survives a no-SSL build is everything declared before the first `#ifdef QB_HAS_SSL` inside the class (which opens at `qb/src/qb/io/crypto.h:346`) plus the members inside the region the header marks *OpenSSL-free* — a region that still nests `#ifdef` stretches of its own, so membership is per declaration, not per line range. Concretely: the hex codec `to_hex_string` / `hex_value` / `hex_to_string`, `xor_bytes`, `constant_time_compare`, `random_generator<T>()`, both `generate_random_string` overloads, the eight `range_*` character-set constants, and the enums (`SymmetricAlgorithm`, `DigestAlgorithm`, `KdfAlgorithm`, `Argon2Params`, `Argon2Variant`, `ECIESMode`, `EnvelopeFormat`). Read the gate per member, not per page. _(`qb/src/qb/io/crypto.h:39-44` and `:212` for the gate and the class; the marked region opens at `:397-400` and closes at `:718`; the hex/compare five are `:413`, `:424`, `:434`, `:614`, `:716`; the random helpers are `:288-298`, `:314-324`, `:340-344`; the ranges `:218-271`.)_

### Hashing and encoding

```cpp
#include <qb/io/crypto.h>

// Digest of a std::string -> the RAW digest bytes, NOT hex (iterations defaults to 1)
std::string h = qb::crypto::sha256("payload");          // 32 raw bytes
std::string m = qb::crypto::md5("payload");             // 16 raw bytes
//   also: qb::crypto::sha1 (20), qb::crypto::sha512 (64)
//   An EMPTY string means the digest was not computed (OpenSSL refused it): refuse it when comparing two digests.

// Hex is a separate step, and the default range is UPPERCASE.
std::string hex = qb::crypto::to_hex_string(h, qb::crypto::range_hex_lower);

// Generic digest over bytes -> raw byte vector
std::vector<unsigned char> data = /* ... */;
auto digest = qb::crypto::hash(data, qb::crypto::DigestAlgorithm::SHA256);

// HMAC over bytes
std::vector<unsigned char> key = /* ... */;
auto mac = qb::crypto::hmac(data, key, qb::crypto::DigestAlgorithm::SHA256);

// Base64 / Base64URL
std::string b64    = qb::crypto::base64_encode(data.data(), data.size());
auto        raw    = qb::crypto::base64_decode(b64);
std::string b64url = qb::crypto::base64url_encode(data);
```
<!-- src: qb/tests/io/unit/crypto/crypto-primitives.cpp:155-161 -->

> **The `std::string` digest overloads return raw bytes, not hex.** `sha256(const std::string&)` resizes its result to `SHA256_DIGEST_LENGTH` and writes the digest straight in — no encoding step (`qb/src/qb/io/crypto.cpp:246-256`); `md5`, `sha1` and `sha512` have the same shape (`:195-204`, `:226-236`, `:266-276`), as does the `std::istream` family through `crypto::evp` (`:123-159`). Their Doxygen now says so too; through 3.3 it said "as a hexadecimal string". The suite is the honest reference: every digest assertion in `qb/tests/io/unit/crypto/crypto-primitives.cpp:155-161` wraps the call in `to_hex_string(..., range_hex_lower)` to get hex, and the test at `:256-259` states the raw-bytes behaviour outright. Two consequences: a length check against 64 characters fails, and `to_hex_string`'s default `range` is `range_hex_upper` (`qb/src/qb/io/crypto.h:413`), so lowercase hex needs the explicit argument shown above.

The `std::string` hashing overloads take an `iterations` count (default `1`). `DigestAlgorithm` covers `MD5`, `SHA1`, `SHA224`, `SHA256`, `SHA384`, `SHA512`, `BLAKE2B512`, and `BLAKE2S256`. _(`qb/src/qb/io/crypto.h:277,459-543`.)_

### Random data

| Function | Backing | Use |
|---|---|---|
| `generate_random_bytes(size_t)` | OpenSSL `RAND_bytes` (CSPRNG) | Keys, IVs, salts. |
| `generate_secure_random_string(len, range)` | OpenSSL `RAND_bytes` (CSPRNG) | Passwords, tokens, session IDs. |
| `generate_salt(size_t)` | OpenSSL `RAND_bytes` (CSPRNG) | Argon2/PBKDF2 salts. |
| `generate_random_string(len, range)` | `std::mt19937` | Non-cryptographic only (e.g. test fixtures). |

`generate_random_string` is seeded from `std::random_device` but uses a Mersenne Twister and is **not** cryptographically secure; use `generate_secure_random_string` for any security-sensitive value. Its alphabet is anything with `size()` and `operator[]` (`std::string_view`, `std::string`, `std::array<char, N>`) or a string literal / `char` array, whose terminating NUL is not drawn; both generators throw `std::invalid_argument` on an empty alphabet. `range_byte` is the 256 byte values (Huly QB-342, QB-343). _(`qb/src/qb/io/crypto.h:300-373,625,953`.)_

Note which of the four survives a no-SSL build: only `generate_random_string`, the one you must not use for anything security-sensitive. The three CSPRNG-backed entries are inside `#ifdef QB_HAS_SSL` (`qb/src/qb/io/crypto.h:361`, `:625`, `:953`), so a build without OpenSSL does not get a weaker secure generator — it does not get one at all, and the call site fails to compile.

### Symmetric encryption (AEAD)

```cpp
#include <qb/io/crypto.h>
using C = qb::crypto;

auto key = C::generate_key(C::SymmetricAlgorithm::AES_256_GCM);
auto iv  = C::generate_iv (C::SymmetricAlgorithm::AES_256_GCM);

std::vector<unsigned char> plaintext = /* ... */;
std::vector<unsigned char> aad       = /* optional additional authenticated data */;

auto ct = C::encrypt(plaintext, key, iv, C::SymmetricAlgorithm::AES_256_GCM, aad);
auto pt = C::decrypt(ct,        key, iv, C::SymmetricAlgorithm::AES_256_GCM, aad);
// pt is EMPTY if the GCM authentication tag fails — treat empty as authentication
// failure, never as "decrypted to nothing".
```
<!-- src: qb/src/qb/io/crypto.h:660-679 -->

`SymmetricAlgorithm` covers AES-CBC and AES-GCM at 128/192/256-bit, plus `CHACHA20_POLY1305`. For AEAD modes, `encrypt` appends and `decrypt` verifies the authentication tag; a failed tag yields an empty result. _(`qb/src/qb/io/crypto.h:274,660-679`.)_

**No buffer is too large.** OpenSSL's update functions, `RAND_bytes` and its base64 calls take an `int` length. Handed over unchecked, a `size_t` wraps modulo 2^32 — `encrypt` of 4 GiB + 17 bytes used to return the ciphertext of 17 bytes with a valid tag, and no error (Huly QB-973). Every such length now goes through one helper, `qb::detail::for_each_openssl_chunk`: `encrypt`/`decrypt`, `generate_random_bytes`/`secure_random_fill` and the base64 codecs process buffers of any size, a chunk of whole blocks at a time (the output is the same as one call). A length OpenSSL cannot take in pieces — a PBKDF2 password, salt or key length, an HMAC key — throws `std::length_error` past INT_MAX rather than wrapping. `qb/tests/io/unit/crypto/crypto-primitives.cpp` proves the 4 GiB round trips in its opt-in `CryptoBeyondIntMax.*` cases (about 13 GB of memory; run by name with `--gtest_also_run_disabled_tests`).

### Key derivation and password hashing

```cpp
#include <qb/io/crypto.h>
using C = qb::crypto;

// Password hashing (Argon2id by default) -> self-describing encoded string.
std::string stored = C::hash_password("correct horse battery staple");
bool ok            = C::verify_password("correct horse battery staple", stored); // throws when it could not judge

// Lower-level derivation
auto salt = C::generate_salt(16);
auto dk   = C::derive_key("password", salt, /*key_length*/ 32,
                          C::KdfAlgorithm::Argon2);   // or PBKDF2 / HKDF
```
<!-- src: qb/src/qb/io/crypto.h:895-897 -->

`KdfAlgorithm` is `PBKDF2`, `HKDF`, or `Argon2`; `derive_key` defaults to `Argon2` with `iterations = 10000` (used only by PBKDF2) and a default `Argon2Params`. Dedicated entry points exist for each primitive: `pbkdf2`, `hkdf`, `argon2_kdf`. `Argon2Params` defaults to `t_cost = 3`, `m_cost = 1 << 16` KiB, `parallelism = 1`; `Argon2Variant` is `Argon2d`, `Argon2i`, or `Argon2id`. _(`qb/src/qb/io/crypto.h:558,802-823,857,874,895-897`.)_

> **Argon2 is an optional dependency.** The `QB_HAS_ARGON2` macro is set only when the Argon2 library is found, and that probe runs only when OpenSSL is present (`qb/cmake/qbDependencies.cmake:133-156`). When Argon2 is absent, `hash_password` and Argon2-mode `derive_key` **silently fall back to PBKDF2-HMAC-SHA256** (with a different self-describing hash prefix — `$pbkdf2-sha256$i=…` instead of `$argon2…$`) rather than failing or warning (`qb/src/qb/io/crypto_advanced.cpp:159-181` for `argon2_kdf`, `:428-453` for `hash_password`, whose `#else` branch writes that prefix at `:452`). The stored-hash format therefore depends on how the framework was built: a build with SSL but without the Argon2 library stores PBKDF2 hashes even though the API defaults read as "Argon2id". `verify_password` is gated the same way, so it only validates the format its own build produces — a hash written by one build configuration will not verify against a binary built the other way. Confirm `QB_HAS_ARGON2` if you require Argon2id, and keep the build configuration consistent across any services that share a hash store.

### Asymmetric cryptography

`crypto` provides RSA, ECDSA, EdDSA, and X25519 over PEM-encoded keys, plus hybrid schemes:

- **Key generation:** `generate_rsa_keypair(bits = 2048)`, `generate_ec_keypair(curve = "prime256v1")`, `generate_ed25519_keypair()`, `generate_x25519_keypair()` — each returns a `std::pair<std::string, std::string>` of `{private_pem, public_pem}`.
- **Sign / verify:** `rsa_sign`/`rsa_verify`, `ec_sign`/`ec_verify` (default `DigestAlgorithm::SHA256`), `ed25519_sign`/`ed25519_verify`.
- **Key agreement:** `x25519_key_exchange` — two overloads, one taking raw-byte keys and one taking PEM strings, both returning the shared secret as `std::vector<unsigned char>`. There is **no** `ecdh_derive_secret`: X25519 is the only key agreement qb implements, and an ECDH over a `generate_ec_keypair` curve is not exposed.
- **Hybrid encryption:** `ecies_encrypt`/`ecies_decrypt` (`ECIESMode::STANDARD | AES_GCM | CHACHA20`, default `AES_GCM`). These take **raw-byte keys only** — there is no PEM/`std::string` overload and no `DigestAlgorithm` parameter, so a `generate_ec_keypair` PEM will not fit; use `generate_x25519_keypair_bytes()`. `ecies_encrypt` returns `{ephemeral_public_key, ciphertext}` **in that order**, while `ecies_decrypt(ciphertext, ephemeral_public_key, recipient_private_key, …)` takes them the other way round — passing the pair straight through throws `Failed to create public key from raw bytes`. Prefer the AEAD modes: `STANDARD` is AES-256-CBC with no MAC (see the warning on `ECIESMode`).

_(`qb/src/qb/io/crypto.h:727-781,983-1038,1047-1138`.)_

> **`envelope_encrypt` / `envelope_decrypt` do not exist.** This page used to list them, and so did
> `llm/qb.llm.api.md`, complete with default arguments. Nothing of the sort was ever declared in
> `crypto.h` — a caller gets a compile error, not a link error. What is real is the `EnvelopeFormat`
> enum (`RAW | JSON | BASE64`), which **no function in the tree consumes**; it is a leftover of a
> feature that was never written. For authenticated encryption that binds unencrypted metadata to
> the ciphertext — the job the name suggests — use the pair below instead.

**Authenticated encryption with associated metadata.** `encrypt_with_metadata(plaintext, key, metadata, algorithm = SymmetricAlgorithm::AES_256_GCM)` returns a structured `std::string` carrying IV, AAD and tag; the `metadata` travels in the clear but is authenticated, so tampering with it fails decryption. `decrypt_with_metadata(ciphertext, key, algorithm = SymmetricAlgorithm::AES_256_GCM)` returns `std::optional<std::pair<std::vector<unsigned char>, std::string>>` — `{plaintext, metadata}` on success, and an **empty optional** on any authentication failure, so check it before using either half. An envelope sealed over an empty plaintext opens to an empty vector: unlike `decrypt`, whose empty result means a failed tag, the optional keeps the two apart (Huly QB-346).

<!-- src: qb/src/qb/io/crypto.h:1106-1107 (encrypt_with_metadata), :1122-1124 (decrypt_with_metadata) -->

```cpp
auto key = qb::crypto::generate_key(qb::crypto::SymmetricAlgorithm::AES_256_GCM);
std::vector<unsigned char> plain{'h', 'i'};

std::string sealed = qb::crypto::encrypt_with_metadata(plain, key, "user=42");
if (auto opened = qb::crypto::decrypt_with_metadata(sealed, key)) {
    auto &[data, metadata] = *opened;   // metadata == "user=42", authenticated
}
```

### Constant-time comparison and secure tokens

`constant_time_compare(a, b)` compares two byte vectors without short-circuiting (use it for HMACs and password hashes). `generate_token(payload, key, ttl)` produces an encrypted, authenticated token; `verify_token(token, key)` returns the payload or an empty string on any failure (tampering, malformed input, or expiry); no memory to judge the token is no failure of it, and throws `std::bad_alloc`. _(`qb/src/qb/io/crypto.h:716,910-924`.)_

```cpp
auto key = qb::crypto::generate_key(qb::crypto::SymmetricAlgorithm::AES_256_GCM);

// ttl is a qb::duration; zero() means the token never expires.
std::string token = qb::crypto::generate_token("session:abc", key, qb::duration{std::chrono::hours(1)});

std::string payload = qb::crypto::verify_token(token, key);  // "" if invalid/expired
```
<!-- src: qb/src/qb/io/crypto.h:910-924 -->

`generate_token` takes its `ttl` as a `qb::duration` (`qb::duration::zero()` disables expiry). The embedded `exp` claim is `duration_cast` to whole seconds and uses wall-clock time (`system_clock`), so sub-second TTL precision is lost and expiry is subject to system clock changes — consistent with the canonical model where expiry is a `wall_time` concept. _(`qb/src/qb/io/crypto_advanced.cpp:238,242-244`.)_

---

## JSON Web Tokens (`qb::jwt`)

`qb::jwt` implements RFC 7519 over `qb::crypto`'s OpenSSL-backed members — and unlike `crypto.h`, whose gate is per member, `crypto_jwt.h` is gated as a **whole header**: it `#error`s on include when `QB_HAS_SSL` is undefined. Every entry point is a static member of `class jwt`. _(the gate is `qb/src/qb/io/crypto_jwt.h:36-38`; `class jwt` is `:58`.)_

Supported `Algorithm` values: `HS256/384/512` (HMAC), `RS256/384/512` (RSASSA-PKCS1-v1_5), `ES256/384/512` (ECDSA on P-256/P-384/P-521), and `EdDSA` (Ed25519). _(`qb/src/qb/io/crypto_jwt.h:63-74`.)_

```cpp
#include <qb/io/crypto_jwt.h>
using qb::jwt;

// --- Create with standard claims ---
std::map<std::string, std::string> claims{{"user_id", "12345"}};

jwt::CreateOptions opt;
opt.algorithm = jwt::Algorithm::HS256;
opt.key       = "my-256-bit-secret";

std::string token = jwt::create_token(
    claims,
    /*issuer*/   "test-issuer",
    /*subject*/  "user-12345",
    /*audience*/ "test-audience",
    /*expires_in*/ std::chrono::seconds(3600),
    /*not_before*/ std::chrono::seconds(0),
    /*jti*/      "token-id-123",
    opt);

// --- Verify ---
jwt::VerifyOptions vopt;
vopt.algorithm = jwt::Algorithm::HS256;
vopt.key       = "my-256-bit-secret";

jwt::ValidationResult result = jwt::verify(token, vopt);
if (result.is_valid()) {
    const std::string &uid = result.payload.at("user_id");
} else if (result.error == jwt::ValidationError::TOKEN_EXPIRED) {
    // handle expiry
}
```
<!-- src: qb/tests/io/unit/crypto/crypto-jwt.cpp:212-236 -->

`create_token` takes `expires_in` and `not_before` as `std::chrono::seconds` offsets from "now" (RFC 7519 NumericDate is seconds). `exp` is emitted only when `expires_in.count() > 0` and `nbf` only when `not_before.count() > 0`; passing zero omits the claim. `verify` returns a `ValidationResult` whose `error` is one of `NONE`, `INVALID_FORMAT`, `INVALID_SIGNATURE`, `TOKEN_EXPIRED`, `TOKEN_NOT_ACTIVE`, `INVALID_ISSUER`, `INVALID_AUDIENCE`, `INVALID_SUBJECT`, or `CLAIM_MISMATCH`; `is_valid()` is `error == NONE`. _(`qb/src/qb/io/crypto_jwt.h:79-103,195-198`; `qb/src/qb/io/crypto_jwt.cpp:426-432`.)_

`VerifyOptions::clock_skew` is a `std::chrono::seconds` tolerance (default `0`) applied to the *current-time* side of the `exp`/`nbf` comparison — not to the token-supplied claim — to absorb clock drift without overflowing on extreme claim values. `verify` accepts `exp`/`nbf` as either a JSON number or a numeric string and fails closed (`INVALID_FORMAT`) on malformed values — a number past INT64_MAX included, which an earlier version read as a negative date (Huly QB-348). A token is exactly three non-empty `.`-separated segments: one more `.`, or an empty segment, is `INVALID_FORMAT` (Huly QB-349). `decode(token)` returns the `TokenParts` (header, payload, signature) *without* verification and throws `std::runtime_error` on a malformed token, by the same three-segment rule. _(`qb/src/qb/io/crypto_jwt.h:158,208,210-217`; `qb/src/qb/io/crypto_jwt.cpp:545-591,593-606`.)_

---

## Compression (`qb::gzip`, `qb::deflate`)

zlib-backed gzip and deflate. Requires `QB_WITH_COMPRESSION` → `QB_HAS_COMPRESSION`. The convenience namespaces `qb::gzip` and `qb::deflate` are `using`-aliases of `qb::compression::gzip` / `qb::compression::deflate`. _(`qb/src/qb/io/compression.h:1068,1079`.)_

```cpp
#include <qb/io/compression.h>

std::string original = "some data to compress, repeated many times ...";

// One-shot string round trip (level defaults to Z_DEFAULT_COMPRESSION).
std::string compressed   = qb::gzip::compress(original.c_str(), original.size());
std::string decompressed = qb::gzip::uncompress(compressed.c_str(), compressed.size());
// qb::deflate::compress / uncompress are the raw-deflate equivalents.
```
<!-- src: qb/tests/io/unit/compression/compression-codec.cpp:152-170 (TEST Gzip_All), :172-190 (TEST Deflate_All) -->

`compress(const char* data, size_t size, int level = Z_DEFAULT_COMPRESSION)` and `uncompress(const char* data, size_t size)` return a `std::string`. Generic container overloads, `uncompress(Output&, data, size, max = 0)`, accept a `max` output budget: a non-zero `max` rejects inputs that would inflate beyond it (a decompression-bomb guard), throwing `std::runtime_error`. A truncated or incomplete stream also throws `std::runtime_error`. Any `std::size_t` length is taken whole: zlib counts in 32 bits, so the one-shots feed it in slices it can count (3.3, Huly QB-353). Into a `qb::allocator::pipe<char>` they append, and a call that throws leaves the pipe as it found it. _(the generic `compression::uncompress` is `qb/src/qb/io/compression.h:645-669` over `detail::inflate_into` (`:518-581`), with the `max` rejections at `:521-522` and `:563-565` and the truncated-stream throw at `:577-579`; the `std::string` one-shots are `:761` / `:830` for deflate and `:932` / `:1001` for gzip; the `max = 0` container overloads are `:773-775` and `:944-946`. Tests: `qb/tests/io/unit/compression/compression-codec.cpp:194-207,231-240`.)_

> **The one-shot `uncompress` shown above has no budget.** `gzip::uncompress(const char*, size_t)` and its deflate twin call the template with the default `max = 0` (`qb/src/qb/io/compression.cpp:1014-1018`, `:980-984`), which means *no output limit at all*. On attacker-supplied input, use the container overload with an explicit `max` you are willing to allocate. And note what "no budget" costs on an event loop: the inflate loop resizes its output every pass and runs to completion on the calling thread, so a bomb burns a `VirtualCore` and grows memory without bound.

**Before `main` and after it (3.4, Huly QB-1284).** The constructor and the destructor of a global object find every algorithm of the build, and compress as `main` does.
<!-- src: qb/src/qb/io/compression.cpp (kept) -->

**zstd and brotli, opt-in (3.3, Huly QB-79).** A build configured with `-DQB_WITH_ZSTD=ON` and / or `-DQB_WITH_BROTLI=ON` (both need `QB_WITH_COMPRESSION`, and the system library: `libzstd-dev` / `libbrotli-dev`, `brew install zstd brotli`, vcpkg `zstd` / `brotli`) registers `qb::compression::builtin::algorithm::ZSTD` (`"zstd"`) and `BROTLI` (`"br"`) beside gzip and deflate, in both directions, AFTER them -- so a server that picks the first registered codec when the client leaves the choice to it still picks gzip. `make_zstd_compressor(level = 3)` and `make_brotli_compressor(quality = 5, window_bits = 22)` build a tuned compressor (nullptr in a build without the codec); `algorithm::supported("zstd")` says which codecs this build has. Both are OFF by default: asking for one whose library is absent is a configure error, never a silent downgrade. Every provider, zlib's included, honours the same contract: an `is_last` call is repeated until `done`, through any output window; a `has_more` call whose window was too small for its flush is drained by the `has_more` calls with no input that follow, until one returns 0; a decompress call with no input still hands back output an earlier call had no room for; a stream cut short never reports `done` (`qb/src/qb/io/compression.h:275-285`, `:366-375`; `qb/tests/io/unit/compression/codec_contract.h`).

`qb::gzip::is_compressed(data, size)` heuristically detects a gzip or zlib header. For streaming over large or chunked data, `qb::compression::builtin` exposes the `make_compressor("gzip")` / `make_decompressor("gzip")` factories over the `compress_provider` / `decompress_provider` interfaces, which take an `operation_hint` (`is_last` / `has_more`); `qb::compression` itself exposes the `make_compress_factory` / `make_decompress_factory` registries. _(`qb/src/qb/io/compression.h:852-863` for `is_compressed`; `:59-64` for `operation_hint`, `:92` for `compress_provider`, `:138` for `decompress_provider`, `:251` for `namespace builtin`, `:301` / `:309` for `make_compressor` / `make_decompressor`, `:386` / `:397` for the factory registries.)_

---

## URI parsing (`qb::io::uri`)

RFC 3986 parsing and percent-encoding. Construction runs `parse()` immediately; `is_valid()` reports whether the source parsed into a structurally valid URI. Component accessors return `std::string_view` borrowing from the URI's owned source string. _(`qb/src/qb/io/uri.h:195-734` — the whole class; `:198` is the owned `_source`, `:225` the private `parse()` the constructors run, `:545-548` `is_valid()`.)_

```cpp
#include <qb/io/uri.h>

qb::io::uri u{"https://user@www.example.com:8080/a/b?query1=value1&query2=value2#frag"};

if (u.is_valid()) {
    auto scheme = u.scheme();   // "https"  (std::string_view)
    auto host   = u.host();     // "www.example.com"
    auto port   = u.u_port();   // 8080     (uint16_t)
    auto path   = u.path();     // "/a/b"
    auto frag   = u.fragment(); // "frag"

    const std::string &v1 = u.query("query1");  // "value1"
}

// Percent-encoding helpers (static). encode() emits '+' for a space
// (application/x-www-form-urlencoded), and decode() maps '+' back to a space.
std::string enc = qb::io::uri::encode("a b/c");   // "a+b%2Fc"
std::string dec = qb::io::uri::decode(enc);        // "a b/c"
```
<!-- src: qb/tests/io/unit/core/uri-parse.cpp:485-507 -->

`u_port()` parses the port string and returns `0` for a missing, malformed, or out-of-range (`> 65535`) port — it rejects rather than silently truncating (`"99999"` returns `0`, not a wrapped value). `query(name, index = 0)` returns a single decoded value as `std::string const&` (a reference to a static empty string on a miss); `query_or(name, fallback, index = 0)` returns the value **by value** with a custom fallback. `queries()` returns the full `qb::icase_unordered_map<std::vector<std::string>>`, so query keys are case-insensitive and may hold multiple values. `encoded_queries()` returns the raw, undecoded query string. Static helpers `is_valid_scheme`, `is_valid_host`, and `normalize_path` are available for validation and `.`/`..` path resolution. _(`qb/src/qb/io/uri.h:600,626-702,711-725`.)_

`has_query() const noexcept` distinguishes an absent query from an explicitly empty one: `uri{"/p"}.has_query()` is false, while `uri{"/p?"}.has_query()` is true; both return an empty `encoded_queries()` view. A `?` inside the fragment does not introduce a query. Copy/move retain this distinction, and assignment from new text recomputes it. Editing `queries()` still changes only the decoded map. _(`qb/src/qb/io/uri.h:632-634`; `qb/src/qb/io/uri.cpp:1241-1249`; `qb/src/qb/io/uri.cpp:1309-1320`.)_

For a registered scheme without an explicit port, the parser finds the service port without ASCII case: `hTtP://host/` gets 80 and `HtTpS://host/` gets 443. `scheme()` and `source()` still return the original spelling, and a written `:port` takes precedence. An unregistered scheme remains syntactically valid but has no implicit port (`u_port() == 0`), so a client must supply one before connecting. The table of default ports is built by the compiler, so a `uri` may have static storage: one at namespace scope is parsed before `main`, whatever the link order, and the destructor of a static object may make one after it. _(`qb/src/qb/io/uri.cpp:878-896`; `qb/src/qb/io/uri.cpp:1296-1300`; `qb/tests/io/unit/core/uri-static-storage.cpp`; `qb/tests/io/unit/core/uri-parse.cpp`.)_

A `uri` is a value. Copying or moving one carries what it holds — the components, `is_valid()`, `af()` and the `queries()` map with any edit made through it — without parsing the text again, and a moved-from `uri` is a default-constructed one; an edit does not rewrite `source()` or `encoded_queries()` (Huly QB-351: the copy and the move re-parsed the text and lost every edit). Assigning a string gives exactly what constructing a `uri` from it gives: the address family is classified from the new text, never kept from the previous one (Huly QB-350: a `unix://` uri assigned `"tcp://127.0.0.1:80"` stayed `AF_UNIX`). In the authority, a bracketed IPv6 host is followed by nothing or by `:port` — `http://[::1]junk/` is invalid, where its suffix used to be dropped — and an empty port, `example.com:` or `[::1]:`, is the scheme's default (Huly QB-352). _(copies and moves, through the private `uri::adopt_views`: `qb/src/qb/io/uri.cpp:961-987`; the assignments and the authority: `:1554-1597`, `:1133-1168`, `:1185-1192`; `qb/src/qb/io/uri.h:269-281`.)_

A server reads its request targets with `qb::io::uri::origin_form(target)`, not the constructor. The constructor reads a URI reference (RFC 3986 §4.1), where a text that begins with `//` names an authority: `//evil.test/x` is the host `evil.test` and the path `/x`. An HTTP request target in origin-form is an absolute path (RFC 9112 §3.2.1) whose first segment may be empty, and its authority is the `Host` field's. `origin_form()` reads the text as the constructor does with nothing in it read as an authority — `//evil.test/x` is the path `//evil.test/x`, `///x` the path `///x`, the host empty, the query map the same — and its uri is invalid when the text does not begin with `/` (an asterisk-form, an absolute-form or an authority-form target is not origin-form) or holds a byte a request path may not hold (Huly QB-1177: qbm-http's HTTP/1.1 server read its targets as references, so a client chose the host and the route its handlers saw). A request path may hold `[`, `]` and `|` besides what RFC 3986 allows — `qb::io::is_request_path_character()` —, the octets the WHATWG URL Standard leaves unencoded in a path but for `\` (a browser sends `/` for it, and Windows takes it for a separator), so a browser sends `/doc/[1]` or `/search/a|b` as it is (Huly QB-1187); the constructor, which reads the URI a client builds, still refuses them, so `uri("http://h/a|b")` stays invalid. An absolute-form target (RFC 9112 §3.2.2), `http://host/path`, is read with `qb::io::uri::absolute_form(target)`: the constructor's reading with that path grammar, invalid without a scheme followed by `//` — the text an HTTP/2 or HTTP/3 server composes from its pseudo-header fields is read the same way. The target of a CONNECT request is in authority-form (RFC 9112 §3.2.3), a host and a port, which a reference reads as a scheme (`example.com:443` is the scheme `example.com`): `qb::io::uri::authority_form(target)` reads its `host()` and `port()`, and is invalid without either, with a userinfo, a second colon in a reg-name, a path, a query or a fragment; the host's characters and the port's digits are judged as in a reference's authority (an IP literal is not checked to be an IPv6 address), and a server checks the authority itself. A server reads a target INTO the uri its message already holds with `read_origin_form(target)` / `read_absolute_form(target)` / `read_authority_form(target)` (the text replaces `source()` and the components are parsed in place; they return `is_valid()`), which saves the uri built apart and moved into the request: two moves of its strings and its query map, 830 instructions a request on g++ 14, 54 ns of a 263 ns HTTP/1.1 parse. That is all they save in a new message -- qbm-http's HTTP/1.1 parser rebuilds its message for every request --: they reuse only the storage the uri already holds. The six readings are `noexcept`: the in-place readers report an allocation failure -- the copy of the text, the query map -- as a failed read, `false`, the uri left a default-constructed one whose `source()` is empty, which no target that is not empty leaves otherwise; the three factories take a text their caller copied, a by-value parameter whose copy throws there, and return such a uri, `is_valid()` false, when the query map cannot be allocated (Huly QB-1248: an allocation failure terminated the process). _(`qb/src/qb/io/uri.h:415-459`, the in-place readers `:461-495`, the request path set `:160-163`; the readings: `qb/src/qb/io/uri.cpp:1015-1026`, `:1084-1089`, `:1209-1220`, `:1222-1238`, `:1487-1509`, the in-place readers `:1511-1539`.)_

> **`encode` is two functions with different answers.** The `std::string_view` overload shown above is the form-encoding one: space becomes `+`, and everything outside the unreserved set is percent-encoded, `/` included (`qb/src/qb/io/uri.cpp:1437-1459`); its `decode` maps `+` back to a space (`:1425`). The **iterator-pair template** of the same name leaves every reserved character alone — `/` stays `/` — and emits `%20` for a space (`qb/src/qb/io/uri.h:352-374`), and its `decode` does not touch `+` (`:313-335`). So `uri::encode("a b/c")` is `"a+b%2Fc"` while `uri::encode(s.begin(), s.end())` on the same input is `"a%20b/c"`. Pick by which layer you are encoding for — a form field, or a path segment.

---

## Executable location and resource resolution (`qb::io::sys`)

Three free functions in `qb::io::sys` (`qb/io/system/file.h`) let a binary locate itself and the resources shipped alongside it, so it runs correctly from any working directory. _(`qb/src/qb/io/system/file.h:361-389`.)_

```cpp
#include <qb/io/system/file.h>

namespace qb::io::sys {

// Absolute path of the running executable, queried from the OS
// (GetModuleFileNameW / /proc/self/exe / _NSGetExecutablePath) — independent
// of argv[0] and the cwd. Empty path if the platform query fails.
std::filesystem::path self_path();

// self_path().parent_path(); empty if self_path() failed.
std::filesystem::path self_dir();

// Resolve a resource path so it is found regardless of the cwd.
std::filesystem::path resolve_resource(const std::filesystem::path &path);

} // namespace qb::io::sys
```
<!-- src: qb/src/qb/io/system/file.h:361-389 -->

`resolve_resource` returns an **absolute** path unchanged. A **relative** path is looked up first against the current working directory (preserving the historical behaviour), then against the executable's own directory (`self_dir()`). The first candidate that exists wins; if neither exists the original path is returned unchanged so diagnostics report exactly what was requested. This is the self-locating-binary pattern: place an asset next to the executable and `resolve_resource("assets/config.json")` finds it whether the process is launched from its own directory or anywhere else. _(`qb/src/qb/io/system/file.cpp:498-518`.)_

The framework routes file paths it loads through `resolve_resource` so the same convenience applies transparently — SSL certificate/key/CA/DH paths (`qb::io::ssl` context helpers), the qbm-http `StaticFilesMiddleware` `root_directory`, and similar resource paths all resolve relative-to-cwd-then-relative-to-binary.

> Filesystem paths in qb-io are `std::filesystem::path`, so Unicode paths are first-class. URL/URI and remote/wire paths deliberately stay `std::string`.

---

## Synchronous file wrappers (`qb::io::sys::file`)

`qb::io::sys::file` (`qb/io/system/file.h`) is a move-only RAII wrapper over a native file descriptor; `file_to_pipe` and `pipe_to_file` bulk-transfer between a file and a `qb::allocator::pipe<char>`. All three take a `std::filesystem::path`. _(`qb/src/qb/io/system/file.h:56-359`.)_

```cpp
#include <qb/io/system/file.h>
#include <qb/system/allocator/pipe.h>

// Direct descriptor access (open/read/write/close). Unicode paths supported.
qb::io::sys::file f(std::filesystem::path{"data.bin"}, O_RDONLY);
if (f.is_open()) { /* f.read(buf, n); */ }

// File -> pipe. NOT chunked: read() reserves the whole remaining file in the
// pipe up front and issues one ::read() for it (the loop absorbs short reads).
qb::allocator::pipe<char> buffer;
qb::io::sys::file_to_pipe loader(buffer);
if (loader.open("payload.dat"))
    while (loader.read() > 0 && !loader.eof()) {}

// Pipe -> file (truncating overwrite, O_WRONLY|O_CREAT|O_TRUNC).
qb::io::sys::pipe_to_file writer(buffer);
if (writer.open("out.dat"))
    while (writer.write() > 0 && !writer.eos()) {}
```
<!-- src: qb/src/qb/io/system/file.h -->

`file::open(std::filesystem::path const&, int flags = O_RDWR, int mode = 0644)`, the `file(std::filesystem::path const&, int flags = O_RDWR)` constructor, and `file_to_pipe::open` / `pipe_to_file::open` all take a `std::filesystem::path`. On Windows the path's native (wide) representation is opened with `CreateFileW`, so non-ANSI paths are no longer truncated; the descriptor is also opened with `FILE_SHARE_DELETE` so a file can be unlinked or renamed while held, matching POSIX. `file` is move-only — copy is deleted to prevent a double-close. A failure returns -1 with `errno` set, as the POSIX calls do: `read()` / `write()` on a closed file give `EBADF`, and a refused `open()` the system's reason — on Windows the `CreateFileW` error mapped the way the CRT maps it (`ENOENT`, `EACCES`, `EEXIST`, ...). _(`qb/src/qb/io/system/file.cpp:103-203`.)_

Two properties make this a **synchronous** wrapper, and the header says so rather than implying it: `read` and `write` are plain blocking `::read` / `::write`, and `set_nonblocking()` is a deliberate **no-op** (`qb/src/qb/io/system/file.h:183-184`). `file_to_pipe::read()` compounds it by reserving the entire remaining file in one `allocate_back` before its single `::read` (`qb/src/qb/io/system/file.cpp:332-353`) — a 2 GB file commits 2 GB up front, and a system that refuses them is a failed read: `-1`, `errno` `ENOMEM`, the file closed (since 3.4, Huly QB-1284). Both matter on a `VirtualCore`: see [what has no coroutine form](./gaps.md#file-io-is-watched-metadata-plus-a-blocking-read).

---

## JSON (`qb::json`, `qb::jsonb`)

`qb/json.h` integrates the `nlohmann/json` library. **qb does not vendor it** — the bundled copy is gone, and nlohmann is resolved system-first (`find_package(nlohmann_json 3.11)`) with a pinned `FetchContent` fallback (`qb/cmake/qbConfig.cmake:119`). That matters to you, not just to qb's build: `qb::json` **is** `nlohmann::json`, so the type crosses qb's API boundary, and the installed package config therefore calls `find_dependency(nlohmann_json 3.11)` unconditionally — from `cmake/qbConfig.cmake.in`, the *installed-package template*, not the build-time options module of the same stem — so a consumer of an installed qb must have the package too, or `find_package(qb)` fails at configure time. See [CMake dependencies](../7_reference/cmake_dependencies.md#third-party-nlohmannjson). `qb::json` is an alias for `nlohmann::json` (brought in via `using namespace nlohmann` inside `qb`), so the full `nlohmann` API is available. `qb::jsonb` is a distinct wrapper struct around `nlohmann::json` (binary-JSON intent) that forwards most operations to an internal `data` member but is a separate type that can be specialized differently in serialization contexts. _(`qb/src/qb/json.h:94-105,282-308`.)_

```cpp
#include <qb/json.h>

qb::json msg = {
    {"type", "ping"},
    {"seq",  7},
    {"tags", {"a", "b"}},
};

std::string wire = msg.dump();              // serialize
qb::json    back = qb::json::parse(wire);   // parse
int         seq  = back["seq"].get<int>();
```
<!-- src: qb/src/qb/json.h -->

A `qb::allocator::pipe<char>::put<qb::json>` specialization lets JSON be written directly into a pipe buffer -- the whole value or nothing: a member whose string is no UTF-8 makes nlohmann's `dump()` throw part-way, and what was written before is taken back, the pipe left as it was found, the exception rethrown (since 3.4, Huly QB-1284: those octets stayed, and went out as a frame cut in the middle) --, and the JSON wire protocol (`qb::protocol::json`) frames JSON over NUL-terminated messages with a nesting-depth guard. See [Protocols](./protocols.md). _(`qb/src/qb/json.h:284-289`.)_

---

## Console output and logging (`qb/io.h`)

`qb/io.h` is the header everything else in `qb-io` includes, and it carries two facilities that are easy to meet by accident.

**`qb::io::cout()` and `qb::io::cerr()`** are temporary stream objects that buffer into a `std::stringstream` and flush the whole thing under a `static std::mutex` in their destructor (`qb/src/qb/io/logger.cpp:76-149`). That is what makes them safe to use from several `VirtualCore` threads without interleaving: one statement, one lock, one insertion into the standard stream. Use them, not bare `std::cout`, anywhere more than one thread can print. Every cut is marked (3.4, Huly QB-1283): a writer that an exception thrown since it was built left -- its statement, or its scope, unwound by it -- or whose stream failed (an inserter could not insert, and the newline after it did nothing) writes what it holds, then ends its unended last line with ` [cut]` and a newline, or, when the cut left no line unended -- nothing written yet, or a newline last --, writes the line `[cut]` -- the text and its mark in one insertion, which no other writer of that stream outside qb's lock can land in the middle of (one that writes to the descriptor itself, a sanitizer's report, can): never the unended start of a line, which the next line written would continue, and nothing lost without a trace. What the stream held is kept -- what a failing field wrote before it failed included -- and the mark names no cause, where nanolog cuts at the field and names it. The count of exceptions in flight is the thread's: a statement a coroutine left mid-way -- its frame destroyed while suspended --, or a writer that lives across a suspension and dies under another unwinding than the one it was built under, is not told apart. The write is best-effort and never throws: a line that cannot be written — a stream failing with its exceptions enabled, a lock or an allocation failure — is lost, the process is not.

```cpp
#include <qb/io.h>

qb::io::cout() << "core " << id << " ready\n";   // whole line flushed under one lock
```

**The `QB_LOG_*` macros** have two backends chosen at build time. Without `QB_WITH_LOGGING` they write through `qb::io::cout()` -- a critical line through `qb::io::cerr()`, since 3.4 -- when `QB_STDOUT_LOGGING` is defined -- each statement in a `try` that keeps an exception derived from `std::exception` (3.4, Huly QB-1283, QB-1284; below) -- and compile to nothing otherwise (`qb/src/qb/io.h:203-282`). With it they route to nanolog, driven by `qb::io::log::init(file_path, roll_MB = 128)` and `qb::io::log::setLevel(Level)` (`qb/src/qb/io.h:87`, `:64`).

> **A logging build writes a file before `main()` runs.** A load-time static, `LogInitializer`, opens the log at `"./qb"` with a 512 MB roll, as `log::init("./qb", 512)` would, unless your code opened one already (`qb/src/qb/io/logger.cpp:268-278`); the level is `INFO` under `NDEBUG`, `DEBUG` otherwise, until `setLevel` changes it. So merely linking `qb::io` in a `QB_WITH_LOGGING` build creates `./qb*.log` relative to the **working directory**, with no call from you. Call `log::init` yourself early if you want it somewhere else; the initializer is compiled out entirely when the option is off. When the file cannot be **opened** — a read-only directory, a directory named `qb.1.log` — the initializer and `log::init` alike print one `WARNING: qb logging is enabled ...` line on `qb::io::cerr`, since every log line is then discarded until `log::init` names a file that opens. The answer is nanolog's own (`nanolog::log_file_opened()`), not a check that the path exists, which a directory of that name passes (Huly QB-327). _(`qb/src/qb/io/logger.cpp:40-69`.)_

**A global object may log from its constructor (3.4, Huly QB-1284).** Whether it runs before that load-time static is the linker's choice -- it does with a static qb-io, whose objects come after the program's --, and the first line logged before it opens the same default log, `./qb.1.log`, and is written there; it crashed, through 3.3. `log::init` and `log::setLevel` called from such a constructor hold: the static leaves the log and the level it finds, and `./qb.1.log` is not opened, where it replaced your log by the default one. A thread cancelled while its line opens the default log ends once it is open.

> **Pitfall — a global object of a Windows DLL.** Windows runs its constructor while it loads the library, and until the library is loaded it starts no thread and ends none: a constructor that waits there for a thread waits for ever. `log::init` does not wait for one (3.4, Huly QB-1331; two calls, or one that replaced the default log, blocked the load): the file of a log it replaces is complete when it returns, and the lines of the last log are written once the library is loaded. A thread your own code starts there -- an engine you `join()`, a task you wait for -- is yours to start later, from a function the program calls. A DLL that carries qb-io stays loaded until the process ends: its log's writer thread holds it, `FreeLibrary` or not.
<!-- src: qb/src/qb/vendor/nanolog/nanolog.cpp (join_writer, start_writer) -->

<!-- src: qb/src/qb/vendor/nanolog/nanolog.h (initialize_default); qb/src/qb/vendor/nanolog/nanolog.cpp (open_default_logger, publish_logger) -->

**A field that cannot be recorded cuts its log line, and memory refused blocks no later statement (3.4, Huly QB-1283).** The record is built in place and queued without a throw of its own. A field the record cannot hold (memory exhausted) or format (its `operator<<` threw an exception derived from `std::exception`, or left its stream failed -- the stream's own verdict: an exception its inserter caught, or a value it could not insert, a streambuf with nothing to insert included) cuts the line there: no later field is recorded, and the line ends with ` [cut: memory exhausted]` or ` [cut: a field could not be formatted]`. Anything else leaves the statement as it would leave any other call, no handler of the logger entered, and the line is not logged: an object of another type the `operator<<` throws, which your own handler receives; the end of its thread (`pthread_cancel()`, `pthread_exit()`), in a `catch` block too; a structured exception under Microsoft's `/EHa`; and what the evaluation of a field's own expression -- your code -- throws. A line the queue cannot take -- the logger's next 8 MiB buffer cannot be allocated -- is dropped and counted, and the next line that can allocate that buffer writes the count as one of its first lines, at CRIT: `[nanolog] N log line(s) dropped: the memory of the logger's next buffer could not be had`; a count line that cannot be queued in its turn puts its count back. A roll of the log file whose next file cannot be opened -- no descriptor left, its directory gone -- or allocated writes on into the current one, loses no line, and is tried again 64 KiB further until it can be made (3.4, Huly QB-1284); the `QB_STDOUT_LOGGING` fallback puts each statement in a `try`: an exception derived from `std::exception` stays in the statement, which cuts the line -- one the evaluation of a field's own expression throws included, where with nanolog that one is the caller's --, anything else leaves it, no handler of it entered, and every cut there -- a throw's, or a field's that failed its stream -- is marked as the line writers mark one (above): after what the stream held, with a mark that names no cause; a line cut by the end of its thread has none. So a log line whose fields cannot throw -- literals, numbers, `what()`, qb's own objects -- is safe in a `noexcept` frame. Until 3.4 the statement threw `std::bad_alloc` -- from a `noexcept` frame, the end of the process --, the queue's failed rotation left it full for good and every later log statement, on any thread, spinning for ever, and a failed roll ended the program from the writer thread.

**A log file that takes no line -- the disk or a quota full -- drops lines, and says how many (3.4, Huly QB-1284).** While its writes fail, each line costs the writer thread one attempt and is counted; no other file is made. Once a write succeeds again -- nothing has to be called -- the log says at CRIT, where the lines are missing, `[nanolog] N log line(s) dropped: the log file could not be written, errno E`, after the end of the one it took in part, marked ` [cut: the log file could not be written]`; the logger tries a last time when it stops, at exit or replaced by `init`: a file still full then keeps no trace of them. After a write that fails for any other reason -- the process's file size limit (`ulimit -f`), in a program that ignores or handles `SIGXFSZ`, which otherwise ends it at that write, its descriptor closed by the program, its server gone, an input/output error -- a file that holds a line is left for the next one, to which the line goes; that one is left in its turn only once it took a line. Until 3.4 each line of a full disk opened, and left empty, a file of its own.

**The log is written on a descriptor of its own (3.4, Huly QB-1284).** It went through a `std::ofstream` until 3.4: a `std::codecvt` the program puts in the global locale is no longer applied to it, and a log whose first file is not on a disk -- a link to `/dev/null`, a pipe, a terminal -- is never rolled, where on macOS one on `/dev/null` went on into a second file, on the disk.

**`log::init` replaces the logger, and other threads may log while it does.** It publishes the new logger first and then stops the one it replaces, which writes what it already holds and closes its file before `init` returns, so a test can read it right after — given another path than the new one, whose file the new logger truncates. A thread that logs during the call never writes into freed memory: its line goes to the new logger, or to the old one when that thread read it before the publication. The old file holds every record up to the first one a thread was still writing when the old logger drained; that record and those after it wait in the old logger, are written by a later `init` that takes it back (into that call's file), and are lost if none does. Until 3.4 the old logger was destroyed before the new one was published: a thread caught inside its log statement wrote into the freed queue, and every thread kept pushing into the old logger while it drained, so `init` did not return while a thread logged faster than the writer wrote (Huly QB-1207). A replaced logger is not freed, since a thread can still be inside it: it is kept with its queue (8 MiB of buffer, touched where written, and 128 KiB of write flags) and the next `init` takes it back, so a process holds at most two of its own. Two `init` calls racing each other each warn about their own file. At exit the published logger is drained the same way, and a line logged after that, from a later static destructor, is dropped instead of being written into a destroyed logger. Two cases skip that drain: another thread holding nanolog's lock at that moment, inside `init` or `log_file_opened()`; and qb-io's statics in a Windows DLL (qb-io built as one, or linked into one), whose writer thread is gone by then, as before. A child of `fork()` that does not exec leaves its parent's logger alone: at its `exit()`, or when its own `init` replaces that logger, it neither joins the parent's writer thread — which it does not have — nor drains or flushes what the parent queued (3.4, Huly QB-1246: that join is undefined, and on macOS the child died of `std::terminate`). Nothing that writer held is lost to the child either: it belongs to the logger, which the child keeps, so LeakSanitizer reports nothing of it at the child's exit (3.4, Huly QB-1246: the writer's last long line and, once the child started a thread, the state `std::thread` had allocated for the writer were reported as leaks). Call `init` in the child before it logs: a line logged into the inherited logger is never written, stays in memory, and can block if the fork caught the parent's writer, or another of its logging threads, inside the queue's lock; after `init` the child logs into a logger of its own, beside its parent's. `init` and `log_file_opened()` can wait for ever when the fork caught another of the parent's threads inside `init` or `log_file_opened()`. A child of `vfork()` must `_exit()`.
<!-- src: qb/src/qb/vendor/nanolog/nanolog.h (initialize, the QB-1207 note); qb/src/qb/vendor/nanolog/nanolog.cpp (publish_logger, NanoLogger::stop / restart, StopAtExit) -->

A log record owns its text: nanolog's writer thread formats it later, so every argument is copied into the record when the statement runs. A char array is copied up to its first NUL and never past its end — it was kept as a pointer, the form meant for string literals, and a buffer the code changed or freed after logging it was read afterwards (Huly QB-366); static text can still be borrowed by saying so, `qb::io::log::stream::string_literal_t(text)`. A `std::string` or `std::string_view` is written whole, NUL bytes included, with the fields after it intact (Huly QB-367). Two things are not copied: the names of the statement's file and function, `__FILE__` and `__func__`, are read when the line is written. So a plugin that logs is not unloaded before the logger it logged to is replaced -- `log::init`, once none of its threads logs any more, writes the lines that logger still holds.

---

## Pitfalls

- **The `std::string` digest overloads return raw bytes.** `sha256("x")` is 32 bytes, not 64 hex characters (the header's Doxygen said otherwise through 3.3). Hex is a separate `to_hex_string` call whose default range is **uppercase**. _(`qb/src/qb/io/crypto.cpp:246-256`; `qb/src/qb/io/crypto.h:413`.)_
- **Empty result means authentication failure — for AEAD only.** `crypto::decrypt` returns an empty vector when a GCM or ChaCha20-Poly1305 tag fails _(`qb/src/qb/io/crypto.h:675-679`)_, and `verify_token` returns an empty string on a failed check _(`qb/src/qb/io/crypto.h:924`)_. A **CBC** algorithm does not: a failed final block **throws** `std::runtime_error` instead. `encrypt` and `decrypt` also throw `std::invalid_argument` on a wrong-size key or IV — the length requirement is exact, not a minimum. Branch on emptiness *and* be ready for the throw. _(`qb/src/qb/io/crypto_modern.cpp:47-61`, `:273`, `:382-386`.)_
- **Everything on this page is synchronous, and some of it is expensive.** `hash_password` defaults to Argon2id with the 64 MiB `Argon2Params` memory cost, and its no-libargon2 fallback is 100 000 PBKDF2 iterations _(`qb/src/qb/io/crypto.h:802-812`, `:963`; `qb/src/qb/io/crypto_advanced.cpp:434`)_; `generate_rsa_keypair(2048)` is the most expensive call in the header; decompression with no `max` is unbounded. None of these belongs on a `VirtualCore` — see [what has no coroutine form](./gaps.md#cryptography-and-compression-are-cpu-work-on-the-calling-thread).
- **An exception out of `verify_password` is no verdict.** It answers `false` for a wrong password and for a text that is no hash, and throws `std::runtime_error` when it could not judge: no memory left for Argon2's 64 MiB, or no thread. Answer that request with an error of the server's, not with "wrong password". The same holds for a token: `jwt::verify`, `verify_token` and `decrypt_with_metadata` throw `std::bad_alloc` when there is no memory to judge it.
- **`generate_random_string` is not cryptographic.** It is a Mersenne Twister. Use `generate_secure_random_string`, `generate_random_bytes`, or `generate_salt` for any security-sensitive value. _(`qb/src/qb/io/crypto.h:300-373`.)_
- **JWT and token TTLs are wall-clock seconds.** `create_token`'s `expires_in`/`not_before` and `generate_token`'s `ttl` resolve to whole-second `exp`/`nbf` claims evaluated against `system_clock`. Sub-second precision is lost and expiry follows wall-clock changes — by design, since expiry is a `wall_time` concept. _(`qb/src/qb/io/crypto_jwt.h:189-197`; `qb/src/qb/io/crypto.h:910-924`.)_
- **`u_port()` returns `0` on failure.** A missing, malformed, or out-of-range port yields `0`, which is indistinguishable from an explicit `:0`. Check `is_valid()` and the raw `port()` string if `0` is meaningful in your scheme. _(`qb/src/qb/io/uri.h:600-610`.)_
- **URI accessors borrow from the URI.** `scheme()`, `host()`, `path()`, etc. return `std::string_view` into the URI's owned source string; do not let them outlive the `uri` object. _(the owned `_source` and the views into it are `qb/src/qb/io/uri.h:198-206`; `scheme()` is `:563-566`, `host()` is `:581-583`, `path()` is `:616-618`.)_
- **The dependency gate is not the same shape in all three headers.** `crypto_jwt.h` without `QB_HAS_SSL` and `compression.h` without `QB_HAS_COMPRESSION` `#error` at the include. `crypto.h` compiles either way — its OpenSSL-backed members are simply absent from `class crypto`, so a no-SSL build fails at the call site (`no member named 'md5'`) instead. Guard optional features behind those defines rather than relying on an include-time failure. _(`qb/src/qb/io/crypto.h:39-44`, `qb/src/qb/io/crypto_jwt.h:36-38`, `qb/src/qb/io/compression.h:40-42`.)_

---

## See also

- [qb-io overview](./README.md) — the async I/O library these utilities ship with.
- [The async runtime](./async_system.md) — where [`qb::duration`](../0_foundations/time.md) parameterizes timers, timeouts, and `sleep`.
- [What has no coroutine form](./gaps.md) — which of these facilities blocks the calling thread, and what to do about it.
- [Protocols](./protocols.md) — JSON, text, and binary framings, including the depth-guarded JSON protocol.
- [SSL/TLS transport](./ssl_transport.md) — the other consumer of the OpenSSL-gated slice.
- [Foundations](../0_foundations/README.md) — the time vocabulary, containers, encoding helpers and the `pipe<char>` buffer these slices are written in terms of.
