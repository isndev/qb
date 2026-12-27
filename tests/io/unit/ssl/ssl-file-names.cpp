/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/ssl/ssl-file-names.cpp
 * @brief The files a TLS context is made of are loaded whatever alphabet their name is written in (Huly QB-1393)
 *
 * OpenSSL takes a char string for a name. On Windows, whose paths are UTF-16, each call of qb that names a file to it made
 * that string with `path::string()`, in the process's ANSI code page. A name that page lacks -- no page has all of
 * "clé-ключ-鍵.pem" -- threw std::system_error out of calls that answer `false`, `nullptr` or `ok()`. Each of those calls is
 * asked here for the same file under three names: of ASCII, of Latin letters, of three alphabets. What it loaded is read
 * back: an authority verifies its certificate. An absent file is refused as it was, whatever its name.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup Tests
 */

#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <ostream>
#include <string>
#include <system_error>

#include <openssl/bio.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509_vfy.h>

#if defined(_WIN32)
#include <process.h> // _getpid
#else
#include <unistd.h> // getpid
#endif

#include <gtest/gtest.h>

#include <qb/io/tcp/ssl/context.h>
#include <qb/io/tcp/ssl/socket.h>

#include "../../shared/ssl_fixtures.h"

using qb::io::ssl::Context;
using qb::io::test::require_ssl_files;
using qb::io::test::ssl_resource_path;

namespace {

namespace fs = std::filesystem;

template <auto Free>
struct freed_by {
    template <typename T>
    void
    operator()(T *held) const {
        Free(held);
    }
};
using context_ptr = std::unique_ptr<SSL_CTX, freed_by<SSL_CTX_free>>;
using x509_ptr    = std::unique_ptr<X509, freed_by<X509_free>>;

/// The 2048-bit group of RFC 7919 (ffdhe2048), as `openssl genpkey -genparam -algorithm DH -pkeyopt group:ffdhe2048` writes it.
constexpr char ffdhe2048[] = "-----BEGIN DH PARAMETERS-----\n"
                             "MIIBCAKCAQEA//////////+t+FRYortKmq/cViAnPTzx2LnFg84tNpWp4TZBFGQz\n"
                             "+8yTnc4kmz75fS/jY2MMddj2gbICrsRhetPfHtXV/WVhJDP1H18GbtCFY2VVPe0a\n"
                             "87VXE15/V8k1mE8McODmi3fipona8+/och3xWKE2rec1MKzKT0g6eXq8CrGCsyT7\n"
                             "YdEIqUuyyOP7uWrat2DX9GgdT0Kj3jlN9K5W7edjcrsZCwenyO4KbXCeAvzhzffi\n"
                             "7MA0BM0oNC9hkXL+nOmFg/+OTxIy7vKBg8P+OxtMb61zO7X8vC7CIAXFjvGDfRaD\n"
                             "ssbzSibBsu/6iGtCOGEoXJf//////////wIBAg==\n"
                             "-----END DH PARAMETERS-----\n";

/// The certificate of the fixtures, read by OpenSSL from memory: no name is involved.
x509_ptr
fixture_certificate() {
    std::ifstream     in(ssl_resource_path("cert.pem"), std::ios::binary);
    const std::string pem{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    BIO *const        bio = BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size()));
    x509_ptr          read{PEM_read_bio_X509(bio, nullptr, nullptr, nullptr)};
    BIO_free(bio);
    return read;
}

/// The folder of this process: another run of this program at the same time, from the same directory, has its own.
fs::path
own_folder() {
#if defined(_WIN32)
    return fs::current_path() / ("ssl-file-names-" + std::to_string(::_getpid()));
#else
    return fs::current_path() / ("ssl-file-names-" + std::to_string(::getpid()));
#endif
}

/// The files of a TLS context in a folder of this run, all of them under names written with `word`.
struct files_named {
    fs::path root, certificate, key, parameters, directory;

    files_named(fs::path const &word, X509 *authority)
        : root(own_folder() / word)
        , certificate(root / with(word, ".cert.pem"))
        , key(root / with(word, ".key.pem"))
        , parameters(root / with(word, ".dh.pem"))
        , directory(root / with(word, ".cas")) {
        fs::create_directories(directory);
        fs::copy_file(ssl_resource_path("cert.pem"), certificate, fs::copy_options::overwrite_existing);
        fs::copy_file(ssl_resource_path("key.pem"), key, fs::copy_options::overwrite_existing);
        std::ofstream(parameters, std::ios::binary) << ffdhe2048;
        char hashed[16];
        std::snprintf(hashed, sizeof hashed, "%08lx.0", X509_subject_name_hash(authority));
        fs::copy_file(ssl_resource_path("cert.pem"), directory / hashed, fs::copy_options::overwrite_existing);
        std::ofstream(directory / fs::path(u8"\u9375 is no authority.pem")) << "no certificate";
        std::ofstream(directory / "00000000.0") << "no certificate";
    }
    ~files_named() {
        std::error_code ignored;
        fs::remove_all(root, ignored);
        fs::remove(root.parent_path(), ignored); // stays while it holds the files of another word
    }
    files_named(files_named const &)            = delete;
    files_named &operator=(files_named const &) = delete;

    static fs::path
    with(fs::path word, char const *end) {
        return word += end;
    }
    /// The same names, of files that are not there.
    void
    take_away() const {
        for (fs::path const &file : {certificate, key, parameters})
            fs::remove(file);
        fs::remove_all(directory);
    }
};

/// Whether `ctx` verifies the certificate of the fixtures: it was given as an authority.
bool
trusts(SSL_CTX *ctx, X509 *certificate) {
    X509_STORE_CTX *const chain = X509_STORE_CTX_new();
    X509_STORE_CTX_init(chain, SSL_CTX_get_cert_store(ctx), certificate, nullptr);
    const bool verified = X509_verify_cert(chain) == 1;
    X509_STORE_CTX_free(chain);
    return verified;
}

context_ptr
raw(SSL_METHOD const *method) {
    return context_ptr{SSL_CTX_new(method)};
}

/// One call of qb that names files to OpenSSL.
struct place {
    char const *what;
    bool (*loads)(files_named const &, X509 *); ///< It answered a success, and what it loaded is there.
    bool answers_absent;                        ///< What it answers for a file that is not there.
};

const place places[] = {
    {"Context::server", [](files_named const &at, X509 *) { return Context::server(at.certificate, at.key).ok(); }, false},
    {"Context::identity", [](files_named const &at, X509 *) { return Context::client().identity(at.certificate, at.key).ok(); }, false},
    {"Context::trust, a file",
     [](files_named const &at, X509 *authority) {
         const Context ctx = Context::client().trust(at.certificate);
         return ctx.ok() && trusts(ctx.native(), authority);
     },
     false},
    {"Context::trust, a directory",
     [](files_named const &at, X509 *authority) {
         const Context ctx = Context::client().trust(at.directory);
         return ctx.ok() && trusts(ctx.native(), authority);
     },
     false},
    {"Context::dh_params", [](files_named const &at, X509 *) { return Context::client().dh_params(at.parameters).ok(); }, false},
    {"create_server_context",
     [](files_named const &at, X509 *) {
         return context_ptr{qb::io::ssl::create_server_context(TLS_server_method(), at.certificate, at.key)} != nullptr;
     },
     false},
    {"load_ca_certificates",
     [](files_named const &at, X509 *authority) {
         const context_ptr ctx = raw(TLS_client_method());
         return qb::io::ssl::load_ca_certificates(ctx.get(), at.certificate) && trusts(ctx.get(), authority);
     },
     false},
    {"load_ca_directory",
     [](files_named const &at, X509 *authority) {
         const context_ptr ctx = raw(TLS_client_method());
         return qb::io::ssl::load_ca_directory(ctx.get(), at.directory) && (!fs::exists(at.directory) || trusts(ctx.get(), authority));
     },
     true}, // OpenSSL looks into a directory when a chain needs it: an absent one holds nothing
    {"configure_mtls_server_context",
     [](files_named const &at, X509 *authority) {
         const context_ptr ctx = raw(TLS_server_method());
         return qb::io::ssl::configure_mtls_server_context(ctx.get(), at.certificate) && trusts(ctx.get(), authority);
     },
     false},
    {"configure_client_certificate",
     [](files_named const &at, X509 *) {
         return qb::io::ssl::configure_client_certificate(raw(TLS_client_method()).get(), at.certificate, at.key);
     },
     false},
    {"configure_dh_parameters_server",
     [](files_named const &at, X509 *) { return qb::io::ssl::configure_dh_parameters_server(raw(TLS_server_method()).get(), at.parameters); },
     false},
};

/// Its answer, and a failure of the case where it threw instead.
void
expect(place const &called, files_named const &at, X509 *authority, bool answer) {
    SCOPED_TRACE(called.what);
    try {
        EXPECT_EQ(called.loads(at, authority), answer);
    } catch (std::exception const &thrown) {
        ADD_FAILURE() << "it threw: " << thrown.what();
    }
}

/// A name, and what the case that uses it is called: a path is not printed, for that throws too.
struct word {
    char const *alphabet;
    fs::path    name;

    friend void
    PrintTo(word const &shown, std::ostream *out) {
        *out << shown.alphabet;
    }
};

const word words[] = {
    {"Ascii", fs::path(u8"key")}, {"Latin", fs::path(u8"cl\u00e9")}, {"ThreeAlphabets", fs::path(u8"cl\u00e9-\u043a\u043b\u044e\u0447-\u9375")}
};

struct SslFileNames : ::testing::TestWithParam<word> {};

std::string
alphabet_of(::testing::TestParamInfo<word> const &info) {
    return info.param.alphabet;
}

} // namespace

/**
 * @test Every call of qb that names a file to OpenSSL finds it, whatever alphabet its name is written in
 */
TEST_P(SslFileNames, AFileIsLoadedWhateverAlphabetItsNameIsWrittenIn) {
    ASSERT_TRUE(require_ssl_files());
    const x509_ptr authority = fixture_certificate();
    ASSERT_NE(authority, nullptr);
    ASSERT_FALSE(trusts(raw(TLS_client_method()).get(), authority.get())) << "the premise: it is trusted by whom is given it";
    const files_named at(GetParam().name, authority.get());
    for (place const &called : places)
        expect(called, at, authority.get(), true);
}

/**
 * @test A file that is not there is refused as a call says it refuses, whatever its name
 */
TEST_P(SslFileNames, AnAbsentFileIsRefusedAndNothingIsThrown) {
    ASSERT_TRUE(require_ssl_files());
    const x509_ptr authority = fixture_certificate();
    ASSERT_NE(authority, nullptr);
    const files_named at(GetParam().name, authority.get());
    at.take_away();
    for (place const &called : places)
        expect(called, at, authority.get(), called.answers_absent);
    const std::string said = Context::client().trust(at.certificate).error();
    const auto        name = at.certificate.filename().u8string();
    EXPECT_NE(said.find(std::string(name.begin(), name.end()) + ": "), std::string::npos) << "the file is named, in UTF-8: " << said;
}

INSTANTIATE_TEST_SUITE_P(Alphabets, SslFileNames, ::testing::ValuesIn(words), alphabet_of);

#ifdef _WIN32
/**
 * @test A file whose name no UTF-8 spells -- half of a surrogate pair, which NTFS takes -- is refused as one that is absent
 */
TEST(SslFileNamesOfWindows, AFileWhoseNameNoUtf8SpellsIsRefusedAndNothingIsThrown) {
    ASSERT_TRUE(require_ssl_files());
    const x509_ptr authority = fixture_certificate();
    ASSERT_NE(authority, nullptr);
    const files_named at(fs::path(std::wstring{L'a', wchar_t(0xD800)}), authority.get());
    ASSERT_TRUE(fs::exists(at.certificate));
    for (place const &called : places)
        expect(called, at, authority.get(), false);
}
#endif
