/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/ssl/ssl-windows-trust.cpp
 * @brief Which authorities a verifying TLS end trusts on Windows when the program names none (Huly QB-1284): those Windows
 *        trusts for that role at that date, and no other.
 *
 * Offline, and no certificate store of the machine or of the user is written: this file compiles qb's own source,
 * windows_trust.cpp, with the calls it makes of Windows replaced by the `seam_` functions below, in place of the object
 * the archive holds. They hand it a store of this process's memory as Windows' ROOT, an engine that trusts that store
 * alone, and then call Windows: its judgement is the real one. They count what is asked, what is handed out and what is
 * given back, and fail the call a case names. The library itself has no such door.
 *
 * What is expected of each limit a root can carry is what Windows answers here, asked by the test itself.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup Tests
 */

#include <winsock2.h>
#include <windows.h>
#include <sddl.h>
#include <wincrypt.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <functional>
#include <latch>
#include <memory>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <qb/io/quic/backend.h>
#include <qb/io/tcp/ssl/context.h>
#include <qb/io/tcp/ssl/socket.h>

#pragma comment(lib, "advapi32.lib") // the registry

#include "../../shared/quic_test_doubles.h"
#include "../../shared/tls_pump.h"

namespace ssl_windows_trust_test {

/// The calls qb makes of Windows, in the order a verification makes them.
enum class call {
    none,
    open_root,
    follow_root,
    arm_engine,
    find_name,
    open_memory,
    add,
    chain,
    policy,
    find_root,
    status_refuses,
    policy_refuses,
    root_by_a_list
};

/// What stands for Windows' ROOT, and what was asked of it.
struct {
    HCERTSTORE          root   = nullptr; ///< the store of the case
    HCERTSTORE          others = nullptr; ///< what stands for Windows' own store of intermediate authorities
    HCERTCHAINENGINE    engine = nullptr; ///< trusts `root` alone
    HCERTSTORE          handle = nullptr; ///< what qb was handed as ROOT, once a process
    HCERTSTORE          kept   = nullptr; ///< `handle`, once qb keeps it for the process
    HKEY                key    = nullptr; ///< where that ROOT is kept, for the case that changes it; else it is `root`
    std::atomic<call>   failing{call::none};
    std::atomic<int>    opened{0};   ///< openings of ROOT
    std::atomic<int>    searched{0}; ///< searches in ROOT
    std::atomic<int>    asked{0};    ///< chains Windows was asked for
    std::atomic<int>    shown{0};    ///< certificates it was shown for them
    std::atomic<int>    held{0};     ///< stores, certificates and chains handed out and not given back; ROOT, kept, is not one
    std::atomic<bool>   dated{false};
    FILETIME            date{};
    PCERT_SIMPLE_CHAIN *one_path = nullptr; ///< the path of a chain that was made two
} windows;

thread_local bool chain_of_a_client = false; ///< the role this thread last asked a chain for

/// The failure a case asked of `which`, as Windows tells one.
bool
fails(call which) {
    ::SetLastError(0xBADu); // whatever a call of Windows leaves there
    return windows.failing == which;
}

template <typename Handle>
Handle
handed(Handle handle) {
    windows.held += handle != nullptr ? 1 : 0;
    return handle;
}

/// Whether Windows' `certificate` is `x`.
bool
same(PCCERT_CONTEXT certificate, X509 *x) {
    unsigned char *der  = nullptr;
    int const      size = i2d_X509(x, &der);
    bool const     yes  = size > 0 && certificate->cbCertEncoded == static_cast<DWORD>(size)
                          && std::memcmp(certificate->pbCertEncoded, der, static_cast<std::size_t>(size)) == 0;
    OPENSSL_free(der);
    return yes;
}

} // namespace ssl_windows_trust_test

using ssl_windows_trust_test::call;
using ssl_windows_trust_test::windows;

HCERTSTORE WINAPI
seam_CertOpenStore(LPCSTR provider, DWORD encoding, HCRYPTPROV_LEGACY cryptography, DWORD flags, void const *name) {
    if (provider == CERT_STORE_PROV_MEMORY)
        return ssl_windows_trust_test::fails(call::open_memory)
                   ? nullptr
                   : ssl_windows_trust_test::handed(::CertOpenStore(provider, encoding, cryptography, flags, name));
    EXPECT_EQ(provider, CERT_STORE_PROV_SYSTEM_W);
    EXPECT_STREQ(static_cast<wchar_t const *>(name), L"ROOT");
    EXPECT_EQ(flags, static_cast<DWORD>(CERT_SYSTEM_STORE_CURRENT_USER | CERT_STORE_OPEN_EXISTING_FLAG | CERT_STORE_READONLY_FLAG))
        << "ROOT is opened to be read, never created nor written";
    ++windows.opened;
    if (ssl_windows_trust_test::fails(call::open_root))
        return nullptr;
    if (windows.key != nullptr) // a store as Windows keeps ROOT, read as qb asked to read ROOT
        windows.handle = windows.root =
            ::CertOpenStore(CERT_STORE_PROV_REG, 0, 0, flags & (CERT_STORE_OPEN_EXISTING_FLAG | CERT_STORE_READONLY_FLAG), windows.key);
    else
        windows.handle = ::CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, nullptr);
    return ssl_windows_trust_test::handed(windows.handle);
}

BOOL WINAPI
seam_CertCloseStore(HCERTSTORE store, DWORD flags) {
    EXPECT_NE(store, windows.kept) << "ROOT is kept for the process";
    --windows.held;
    return ::CertCloseStore(store, flags);
}

std::atomic<int> seam_followed{0}, seam_armed{0};

BOOL WINAPI
seam_CertControlStore(HCERTSTORE store, DWORD flags, DWORD control, void const *what) {
    EXPECT_EQ(store, windows.handle);
    EXPECT_EQ(control, static_cast<DWORD>(CERT_STORE_CTRL_AUTO_RESYNC));
    if (ssl_windows_trust_test::fails(call::follow_root))
        return FALSE;
    ++seam_followed;
    return windows.key == nullptr || ::CertControlStore(store, flags, control, what);
}

BOOL WINAPI
seam_CertResyncCertificateChainEngine(HCERTCHAINENGINE engine) {
    EXPECT_EQ(engine, nullptr) << "Windows' own engine for the user is asked";
    if (ssl_windows_trust_test::fails(call::arm_engine))
        return FALSE;
    ++seam_armed;
    windows.kept = windows.handle;
    --windows.held; // ROOT, followed by both, is kept from here
    return ::CertResyncCertificateChainEngine(windows.engine);
}

PCCERT_CONTEXT WINAPI
seam_CertFindCertificateInStore(HCERTSTORE store, DWORD encoding, DWORD flags, DWORD type, void const *what, PCCERT_CONTEXT previous) {
    EXPECT_EQ(store, windows.handle) << "a certificate is looked for in ROOT alone";
    ++windows.searched;
    if (ssl_windows_trust_test::fails(type == CERT_FIND_EXISTING ? call::find_root : call::find_name))
        return nullptr;
    return ssl_windows_trust_test::handed(::CertFindCertificateInStore(windows.root, encoding, flags, type, what, previous));
}

BOOL WINAPI
seam_CertAddEncodedCertificateToStore(HCERTSTORE store, DWORD encoding, BYTE const *der, DWORD size, DWORD disposition, PCCERT_CONTEXT *added) {
    EXPECT_NE(store, windows.handle) << "nothing is written in ROOT";
    if (ssl_windows_trust_test::fails(call::add))
        return FALSE;
    BOOL const done = ::CertAddEncodedCertificateToStore(store, encoding, der, size, disposition, added);
    if (done && added != nullptr)
        ssl_windows_trust_test::handed(*added);
    return done;
}

BOOL WINAPI
seam_CertFreeCertificateContext(PCCERT_CONTEXT certificate) {
    --windows.held;
    return ::CertFreeCertificateContext(certificate);
}

BOOL WINAPI
seam_CertGetCertificateChain(HCERTCHAINENGINE engine, PCCERT_CONTEXT peer, LPFILETIME date, HCERTSTORE shown, PCERT_CHAIN_PARA para,
                             DWORD flags, LPVOID reserved, PCCERT_CHAIN_CONTEXT *chain) {
    EXPECT_EQ(engine, nullptr) << "Windows' own engine for the user is asked";
    EXPECT_NE(flags & CERT_CHAIN_CACHE_ONLY_URL_RETRIEVAL, 0u) << "a chain could be fetched";
    EXPECT_NE(flags & CERT_CHAIN_DISABLE_AUTH_ROOT_AUTO_UPDATE, 0u) << "an authority could be fetched";
    ++windows.asked;
    for (PCCERT_CONTEXT one = nullptr; (one = ::CertEnumCertificatesInStore(shown, one)) != nullptr;)
        ++windows.shown;
    CERT_ENHKEY_USAGE const &uses = para->RequestedUsage.Usage;
    EXPECT_EQ(uses.cUsageIdentifier, 1u) << "a chain is asked for one role";
    ssl_windows_trust_test::chain_of_a_client =
        uses.cUsageIdentifier == 1 && std::strcmp(uses.rgpszUsageIdentifier[0], szOID_PKIX_KP_CLIENT_AUTH) == 0;
    windows.dated = date != nullptr;
    if (date != nullptr)
        windows.date = *date;
    if (ssl_windows_trust_test::fails(call::chain))
        return FALSE;
    // The two flags are added here whatever was asked: a source that lost one is told above, and reaches no network.
    BOOL const done =
        ::CertGetCertificateChain(windows.engine, peer, date, shown, para,
                                  flags | CERT_CHAIN_CACHE_ONLY_URL_RETRIEVAL | CERT_CHAIN_DISABLE_AUTH_ROOT_AUTO_UPDATE, reserved, chain);
    if (done)
        ssl_windows_trust_test::handed(*chain);
    if (done && windows.failing == call::status_refuses)
        for (DWORD i = 0; i <= (*chain)->cLowerQualityChainContext; ++i)
            const_cast<CERT_CHAIN_CONTEXT *>(i == 0 ? *chain : (*chain)->rgpLowerQualityChainContext[i - 1])->TrustStatus.dwErrorStatus |=
                CERT_TRUST_IS_EXPLICIT_DISTRUST;
    if (done && windows.failing == call::root_by_a_list) {
        // Windows can trust a root by a signed list, whose signer's chain follows the peer's: here the peer's own once more.
        static PCERT_SIMPLE_CHAIN both[2];
        EXPECT_EQ((*chain)->cLowerQualityChainContext, 0u);
        windows.one_path = (*chain)->rgpChain;
        both[0] = both[1]                                  = windows.one_path[0];
        const_cast<CERT_CHAIN_CONTEXT *>(*chain)->rgpChain = both;
        const_cast<CERT_CHAIN_CONTEXT *>(*chain)->cChain   = 2;
    }
    return done;
}

void WINAPI
seam_CertFreeCertificateChain(PCCERT_CHAIN_CONTEXT chain) {
    --windows.held;
    if (windows.failing == call::root_by_a_list) { // given back as Windows made it
        const_cast<CERT_CHAIN_CONTEXT *>(chain)->rgpChain = windows.one_path;
        const_cast<CERT_CHAIN_CONTEXT *>(chain)->cChain   = 1;
    }
    ::CertFreeCertificateChain(chain);
}

BOOL WINAPI
seam_CertVerifyCertificateChainPolicy(LPCSTR policy, PCCERT_CHAIN_CONTEXT chain, PCERT_CHAIN_POLICY_PARA para,
                                      PCERT_CHAIN_POLICY_STATUS status) {
    EXPECT_EQ(policy, CERT_CHAIN_POLICY_SSL);
    EXPECT_EQ(static_cast<SSL_EXTRA_CERT_CHAIN_POLICY_PARA const *>(para->pvExtraPolicyPara)->dwAuthType,
              static_cast<DWORD>(ssl_windows_trust_test::chain_of_a_client ? AUTHTYPE_CLIENT : AUTHTYPE_SERVER))
        << "the policy is asked for another role than the chain";
    if (ssl_windows_trust_test::fails(call::policy))
        return FALSE;
    BOOL const done = ::CertVerifyCertificateChainPolicy(policy, chain, para, status);
    if (windows.failing == call::status_refuses) // the policy alone would have it trusted
        status->dwError = 0;
    if (windows.failing == call::policy_refuses)
        status->dwError = static_cast<DWORD>(CERT_E_UNTRUSTEDROOT);
    return done;
}

#define CertOpenStore seam_CertOpenStore
#define CertCloseStore seam_CertCloseStore
#define CertControlStore seam_CertControlStore
#define CertResyncCertificateChainEngine seam_CertResyncCertificateChainEngine
#define CertFindCertificateInStore seam_CertFindCertificateInStore
#define CertAddEncodedCertificateToStore seam_CertAddEncodedCertificateToStore
#define CertFreeCertificateContext seam_CertFreeCertificateContext
#define CertGetCertificateChain seam_CertGetCertificateChain
#define CertFreeCertificateChain seam_CertFreeCertificateChain
#define CertVerifyCertificateChainPolicy seam_CertVerifyCertificateChainPolicy
#include <qb/io/tcp/ssl/windows_trust.cpp> // the source under test, linked in place of the archive's object
#undef CertOpenStore
#undef CertCloseStore
#undef CertControlStore
#undef CertResyncCertificateChainEngine
#undef CertFindCertificateInStore
#undef CertAddEncodedCertificateToStore
#undef CertFreeCertificateContext
#undef CertGetCertificateChain
#undef CertFreeCertificateChain
#undef CertVerifyCertificateChainPolicy

namespace ssl_windows_trust_test {

constexpr long day = 86400;

/// A certificate and its key, with the dates and the purposes a case gives it.
struct identity {
    std::shared_ptr<X509>     x509;
    std::shared_ptr<EVP_PKEY> key;
};

enum class kind { authority, server, client };

/// `name`, signed by `by` or by itself, valid from `from` to `to` seconds from now; with the key of `same_key` where given.
identity
made(std::string const &name, identity const *by, kind what, long from, long to, identity const *same_key = nullptr,
     std::vector<std::pair<int, std::string>> more = {}) {
    static long serial = static_cast<long>(std::time(nullptr)) % 1000000 * 1000;
    identity    one{{X509_new(), &X509_free}, same_key ? same_key->key : std::shared_ptr<EVP_PKEY>{EVP_EC_gen("P-256"), &EVP_PKEY_free}};
    X509 *const x = one.x509.get();
    X509_set_version(x, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(x), ++serial);
    X509_gmtime_adj(X509_getm_notBefore(x), from);
    X509_gmtime_adj(X509_getm_notAfter(x), to);
    X509_set_pubkey(x, one.key.get());
    std::unique_ptr<X509_NAME, decltype(&X509_NAME_free)> const subject{X509_NAME_new(), &X509_NAME_free};
    X509_NAME_add_entry_by_txt(subject.get(), "CN", MBSTRING_ASC, reinterpret_cast<unsigned char const *>(name.c_str()), -1, -1, 0);
    X509_set_subject_name(x, subject.get());
    X509_set_issuer_name(x, by ? X509_get_subject_name(by->x509.get()) : subject.get());
    more.emplace_back(NID_basic_constraints, what == kind::authority ? "critical,CA:TRUE" : "critical,CA:FALSE");
    more.emplace_back(NID_key_usage, what == kind::authority ? "critical,keyCertSign,cRLSign" : "critical,digitalSignature");
    if (what != kind::authority) {
        more.emplace_back(NID_ext_key_usage, what == kind::server ? "serverAuth" : "clientAuth");
        more.emplace_back(NID_subject_alt_name, "DNS:localhost");
    }
    X509V3_CTX v3;
    X509V3_set_ctx_nodb(&v3);
    X509V3_set_ctx(&v3, by ? by->x509.get() : x, x, nullptr, nullptr, 0);
    for (auto const &[nid, text] : more) {
        X509_EXTENSION *const extension = X509V3_EXT_conf_nid(nullptr, &v3, nid, text.c_str());
        EXPECT_NE(extension, nullptr) << text;
        X509_add_ext(x, extension, -1);
        X509_EXTENSION_free(extension);
    }
    EXPECT_GT(X509_sign(x, by ? by->key.get() : one.key.get(), EVP_sha256()), 0);
    return one;
}

/// A public server's chain, and a client's: the root signed the issuer, the issuer signed them. The leaves are 100 days old.
struct authorities {
    identity root   = made("qb root", nullptr, kind::authority, -3000 * day, 3000 * day);
    identity issuer = made("qb issuer", &root, kind::authority, -2900 * day, 2900 * day);
    identity server = made("localhost", &issuer, kind::server, -100 * day, 200 * day);
    identity client = made("a client", &issuer, kind::client, -100 * day, 200 * day);
};

authorities const &
pki() {
    static authorities const all;
    return all;
}

using limit = std::function<void(PCCERT_CONTEXT)>;

PCCERT_CONTEXT
put(HCERTSTORE store, X509 *x) {
    unsigned char *der   = nullptr;
    int const      size  = i2d_X509(x, &der);
    PCCERT_CONTEXT added = nullptr;
    EXPECT_TRUE(::CertAddEncodedCertificateToStore(store, X509_ASN_ENCODING, der, static_cast<DWORD>(size), CERT_STORE_ADD_ALWAYS, &added));
    OPENSSL_free(der);
    return added;
}

/// `set`, for `one` alone.
limit
only(identity const &one, limit const &set) {
    return [=](PCCERT_CONTEXT certificate) {
        if (same(certificate, one.x509.get()))
            set(certificate);
    };
}

/// Windows for one case: a ROOT of this process's memory that holds `roots`, a store of its own that holds `others`,
/// authorities it knows and does not trust by themselves, and `limited` applied to each. The environment names no location
/// of OpenSSL's. What was handed out is given back when it goes.
class a_windows {
public:
    explicit a_windows(std::vector<identity> const &roots, limit const &limited = {}, std::vector<identity> const &others = {}) {
        for (char const *const name : {X509_get_default_cert_file_env(), X509_get_default_cert_dir_env()}) {
            char const *const value = std::getenv(name);
            _before.emplace_back(name, value ? value : "");
            ::_putenv_s(name, "");
        }
        for (auto const &[store, certificates] : {std::pair{&windows.root, &roots}, std::pair{&windows.others, &others}}) {
            *store = ::CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, nullptr);
            for (auto const &one : *certificates) {
                PCCERT_CONTEXT const kept = put(*store, one.x509.get());
                if (limited)
                    limited(kept);
                ::CertFreeCertificateContext(kept);
            }
        }
        CERT_CHAIN_ENGINE_CONFIG config{};
        config.cbSize             = sizeof(config);
        config.hExclusiveRoot     = windows.root;
        config.cAdditionalStore   = 1;
        config.rghAdditionalStore = &windows.others;
        EXPECT_TRUE(::CertCreateCertificateChainEngine(&config, &windows.engine));
        windows.failing = call::none;
        windows.opened = windows.searched = windows.asked = 0;
        windows.dated                                     = false;
        EXPECT_EQ(windows.held, 0);
        ERR_clear_error();
    }
    a_windows(a_windows const &)            = delete;
    a_windows &operator=(a_windows const &) = delete;
    ~a_windows() {
        EXPECT_EQ(windows.held, 0) << "a store, a certificate or a chain of Windows was not given back";
        windows.failing = call::none;
        ::CertFreeCertificateChainEngine(windows.engine);
        ::CertCloseStore(windows.root, 0);
        ::CertCloseStore(windows.others, 0);
        windows.root   = nullptr;
        windows.others = nullptr;
        windows.engine = nullptr;
        for (auto const &[name, value] : _before)
            ::_putenv_s(name.c_str(), value.c_str());
    }

    /// What Windows itself says of `peer`, which sends `sent`: its chain, then its policy for TLS, for the role.
    [[nodiscard]] static bool
    trusts(identity const &peer, std::vector<identity> const &sent, bool of_a_client) {
        HCERTSTORE const     shown = ::CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, nullptr);
        PCCERT_CONTEXT const leaf  = put(shown, peer.x509.get());
        for (auto const &one : sent)
            ::CertFreeCertificateContext(put(shown, one.x509.get()));
        LPSTR           usage = const_cast<LPSTR>(of_a_client ? szOID_PKIX_KP_CLIENT_AUTH : szOID_PKIX_KP_SERVER_AUTH);
        CERT_CHAIN_PARA para{};
        para.cbSize                = sizeof(para);
        para.RequestedUsage.dwType = USAGE_MATCH_TYPE_OR;
        para.RequestedUsage.Usage  = {1, &usage};
        PCCERT_CHAIN_CONTEXT chain = nullptr;
        bool                 yes   = false;
        if (::CertGetCertificateChain(windows.engine, leaf, nullptr, shown, &para, CERT_CHAIN_CACHE_ONLY_URL_RETRIEVAL, nullptr, &chain)) {
            SSL_EXTRA_CERT_CHAIN_POLICY_PARA tls{};
            tls.cbSize     = sizeof(tls);
            tls.dwAuthType = of_a_client ? AUTHTYPE_CLIENT : AUTHTYPE_SERVER;
            CERT_CHAIN_POLICY_PARA policy{};
            policy.cbSize            = sizeof(policy);
            policy.pvExtraPolicyPara = &tls;
            CERT_CHAIN_POLICY_STATUS status{};
            status.cbSize = sizeof(status);
            yes           = ::CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, chain, &policy, &status) && status.dwError == 0
                            && chain->TrustStatus.dwErrorStatus == 0;
            ::CertFreeCertificateChain(chain);
        } else
            ADD_FAILURE() << "Windows builds no chain: " << ::GetLastError();
        ::CertFreeCertificateContext(leaf);
        ::CertCloseStore(shown, 0);
        return yes;
    }

private:
    std::vector<std::pair<std::string, std::string>> _before;
};

/// What an end shows: its certificate, and those it sends with it.
void
show(SSL_CTX *ctx, identity const &own, std::vector<identity> const &sent) {
    ASSERT_EQ(SSL_CTX_use_certificate(ctx, own.x509.get()), 1);
    ASSERT_EQ(SSL_CTX_use_PrivateKey(ctx, own.key.get()), 1);
    for (auto const &one : sent)
        SSL_CTX_add1_chain_cert(ctx, one.x509.get());
}

qb::io::ssl::Context
a_server(identity const &own, std::vector<identity> const &sent) {
    auto server = qb::io::ssl::Context::adopt(SSL_CTX_new(TLS_server_method()));
    show(server.native(), own, sent);
    return server;
}

/// A PEM file that holds the certificate of `one`, removed with it.
class a_file_of {
public:
    explicit a_file_of(X509 *one)
        : _path((std::filesystem::temp_directory_path()
                 / ("qb-authority-" + std::to_string(::GetCurrentProcessId()) + '-' + std::to_string(++_made) + ".pem"))
                    .string()) {
        std::unique_ptr<BIO, decltype(&BIO_free)> const out{BIO_new_file(_path.c_str(), "w"), &BIO_free};
        EXPECT_TRUE(out != nullptr && PEM_write_bio_X509(out.get(), one) == 1) << _path;
    }
    a_file_of(a_file_of const &)            = delete;
    a_file_of &operator=(a_file_of const &) = delete;
    ~a_file_of() {
        std::error_code ignored;
        std::filesystem::remove(_path, ignored);
    }
    [[nodiscard]] std::string const &
    path() const noexcept {
        return _path;
    }

private:
    static inline int _made = 0;
    std::string       _path;
};

/// How a verification of the peer ended: whether the handshake completed, and the code OpenSSL keeps.
struct ended {
    bool completed = false;
    long code      = -1;

    bool operator==(ended const &) const = default;
    friend void
    PrintTo(ended const &end, std::ostream *out) {
        *out << (end.completed ? "completed" : "refused") << ", " << end.code << " (" << X509_verify_cert_error_string(end.code) << ')';
    }
};
ended const accepted{true, X509_V_OK};
ended const nobody_trusts_it{false, X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY};

/// One handshake, in memory, each end stepped in turn by this thread.
struct handshake {
    std::unique_ptr<SSL, decltype(&SSL_free)> client, server;

    handshake(SSL_CTX *client_ctx, SSL_CTX *server_ctx, char const *host = "localhost")
        : client(SSL_new(client_ctx), &SSL_free)
        , server(SSL_new(server_ctx), &SSL_free) {
        BIO *near_end = nullptr, *far_end = nullptr;
        BIO_new_bio_pair(&near_end, 0, &far_end, 0);
        SSL_set_bio(client.get(), near_end, near_end);
        SSL_set_bio(server.get(), far_end, far_end);
        SSL_set_connect_state(client.get());
        SSL_set_accept_state(server.get());
        SSL_set1_host(client.get(), host);
    }
    /// Runs it, and says how the verification of the end that `server_verifies` names went.
    ended
    run(bool server_verifies = false) {
        int of_client = 0, of_server = 0;
        for (int i = 0; i < 16 && !(of_client == 1 && of_server == 1); ++i) {
            if (of_client != 1)
                of_client = SSL_do_handshake(client.get());
            if (of_server != 1)
                of_server = SSL_do_handshake(server.get());
        }
        return {(server_verifies ? of_server : of_client) == 1, SSL_get_verify_result(server_verifies ? server.get() : client.get())};
    }
};

/// A client with no authority named, and a server that shows `own` and sends `sent`.
ended
client_verifies(identity const &own, std::vector<identity> const &sent, char const *host = "localhost") {
    auto const client = qb::io::ssl::Context::client();
    auto const server = a_server(own, sent);
    auto const end    = handshake(client.native(), server.native(), host).run();
    ERR_clear_error();
    return end;
}

/// A server that verifies its client and names no authority but the system's, and a client that shows `own`.
ended
server_verifies(identity const &own, std::vector<identity> const &sent) {
    auto server = a_server(pki().server, {pki().issuer});
    server.trust_system().verify(qb::io::ssl::VerifyMode::peer_require);
    auto client = qb::io::ssl::Context::adopt(SSL_CTX_new(TLS_client_method()));
    show(client.native(), own, sent);
    auto const end = handshake(client.native(), server.native()).run(true);
    ERR_clear_error();
    return end;
}

FILETIME
from_now(long seconds) {
    FILETIME       now;
    ULARGE_INTEGER value;
    ::GetSystemTimeAsFileTime(&now);
    value.LowPart  = now.dwLowDateTime;
    value.HighPart = now.dwHighDateTime;
    value.QuadPart += static_cast<LONGLONG>(seconds) * 10000000;
    return {value.LowPart, value.HighPart};
}

void
property(PCCERT_CONTEXT root, DWORD id, void const *value, DWORD size) {
    CRYPT_DATA_BLOB blob{size, static_cast<BYTE *>(const_cast<void *>(value))};
    ASSERT_TRUE(::CertSetCertificateContextProperty(root, id, 0, &blob)) << "property " << id;
}

limit
dated(DWORD id, long seconds) {
    return [=](PCCERT_CONTEXT root) {
        FILETIME const when = from_now(seconds);
        property(root, id, &when, sizeof(when));
    };
}

limit
encoded(DWORD id, LPCSTR type, void const *value) {
    return [=](PCCERT_CONTEXT root) {
        BYTE *der  = nullptr;
        DWORD size = 0;
        ASSERT_TRUE(::CryptEncodeObjectEx(X509_ASN_ENCODING, type, value, CRYPT_ENCODE_ALLOC_FLAG, nullptr, &der, &size));
        property(root, id, der, size);
        ::LocalFree(der);
    };
}

limit
purposes(DWORD id, std::vector<LPCSTR> oids) {
    return [=](PCCERT_CONTEXT root) {
        CERT_ENHKEY_USAGE const usage{static_cast<DWORD>(oids.size()), const_cast<LPSTR *>(oids.data())};
        encoded(id, X509_ENHANCED_KEY_USAGE, &usage)(root);
    };
}

limit
both(limit one, limit other) {
    return [=](PCCERT_CONTEXT root) {
        one(root);
        other(root);
    };
}

/// One limit that Windows can keep beside a root of its store.
struct limited_root {
    char const *name;
    limit       set;
};

std::vector<limited_root> const &
limits() {
    static LPCSTR const               server = szOID_PKIX_KP_SERVER_AUTH, client = szOID_PKIX_KP_CLIENT_AUTH, code = szOID_PKIX_KP_CODE_SIGNING;
    static CERT_GENERAL_SUBTREE       elsewhere{};
    static CERT_NAME_CONSTRAINTS_INFO names{1, &elsewhere, 0, nullptr};
    elsewhere.Base.dwAltNameChoice = CERT_ALT_NAME_DNS_NAME;
    elsewhere.Base.pwszDNSName     = const_cast<wchar_t *>(L"example.org");
    static std::vector<limited_root> const all{
        {"NoLimit", [](PCCERT_CONTEXT) {}},
        {"PurposesServer", purposes(CERT_ENHKEY_USAGE_PROP_ID, {server})},
        {"PurposesClient", purposes(CERT_ENHKEY_USAGE_PROP_ID, {client})},
        {"PurposesCodeSigning", purposes(CERT_ENHKEY_USAGE_PROP_ID, {code})},
        {"PurposesNone", purposes(CERT_ENHKEY_USAGE_PROP_ID, {})},
        {"DisallowedSinceYesterday", dated(CERT_DISALLOWED_FILETIME_PROP_ID, -day)},
        {"DisallowedSinceAYear", dated(CERT_DISALLOWED_FILETIME_PROP_ID, -365 * day)},
        {"DisallowedFromTomorrow", dated(CERT_DISALLOWED_FILETIME_PROP_ID, day)},
        {"DisallowedNoDate", [](PCCERT_CONTEXT root) { property(root, CERT_DISALLOWED_FILETIME_PROP_ID, nullptr, 0); }},
        {"DisallowedPurposesServer", purposes(CERT_DISALLOWED_ENHKEY_USAGE_PROP_ID, {server})},
        {"DisallowedPurposesCode", purposes(CERT_DISALLOWED_ENHKEY_USAGE_PROP_ID, {code})},
        {"DisallowedYesterdayForServer",
         both(dated(CERT_DISALLOWED_FILETIME_PROP_ID, -day), purposes(CERT_DISALLOWED_ENHKEY_USAGE_PROP_ID, {server}))},
        {"DisallowedYesterdayForCode",
         both(dated(CERT_DISALLOWED_FILETIME_PROP_ID, -day), purposes(CERT_DISALLOWED_ENHKEY_USAGE_PROP_ID, {code}))},
        {"DisallowedTomorrowForServer",
         both(dated(CERT_DISALLOWED_FILETIME_PROP_ID, day), purposes(CERT_DISALLOWED_ENHKEY_USAGE_PROP_ID, {server}))},
        {"IssuedBeforeAYearAgo", dated(CERT_NOT_BEFORE_FILETIME_PROP_ID, -365 * day)},
        {"IssuedBeforeYesterday", dated(CERT_NOT_BEFORE_FILETIME_PROP_ID, -day)},
        {"IssuedBeforeAYearAgoForServer",
         both(dated(CERT_NOT_BEFORE_FILETIME_PROP_ID, -365 * day), purposes(CERT_NOT_BEFORE_ENHKEY_USAGE_PROP_ID, {server}))},
        {"IssuedBeforeAYearAgoForCode",
         both(dated(CERT_NOT_BEFORE_FILETIME_PROP_ID, -365 * day), purposes(CERT_NOT_BEFORE_ENHKEY_USAGE_PROP_ID, {code}))},
        {"NamesElsewhereAlone", encoded(CERT_ROOT_PROGRAM_NAME_CONSTRAINTS_PROP_ID, X509_NAME_CONSTRAINTS, &names)},
        {"DisallowedAsACASinceYesterday", dated(CERT_DISALLOWED_CA_FILETIME_PROP_ID, -day)},
    };
    return all;
}

class ALimitOfARoot : public ::testing::TestWithParam<std::size_t> {};

/**
 * @test Whatever limit Windows keeps beside a root, a peer is accepted when Windows trusts it for its role, and refused with
 *       the code of an authority nobody trusts when it does not. In both roles.
 */
TEST_P(ALimitOfARoot, IsWindowsAnswer) {
    auto const     &row = limits()[GetParam()];
    a_windows const here({pki().root}, row.set);
    for (bool const of_a_client : {false, true}) {
        SCOPED_TRACE(of_a_client ? "a server verifies its client" : "a client verifies its server");
        identity const &peer   = of_a_client ? pki().client : pki().server;
        bool const      trusts = a_windows::trusts(peer, {pki().issuer}, of_a_client);
        RecordProperty(of_a_client ? "windows_trusts_a_client" : "windows_trusts_a_server", trusts ? "yes" : "no");
        windows.asked  = 0;
        auto const end = of_a_client ? server_verifies(peer, {pki().issuer}) : client_verifies(peer, {pki().issuer});
        EXPECT_EQ(end, trusts ? accepted : nobody_trusts_it);
        EXPECT_EQ(windows.asked, 1) << "Windows is asked once a verification";
        // The same peer, expired: a limit is not taken for its date, those that stop the root at a date no more than the others.
        identity const late     = made("localhost", &pki().issuer, of_a_client ? kind::client : kind::server, -100 * day, -day);
        auto const     late_end = of_a_client ? server_verifies(late, {pki().issuer}) : client_verifies(late, {pki().issuer});
        EXPECT_EQ(late_end, trusts ? (ended{false, X509_V_ERR_CERT_HAS_EXPIRED}) : nobody_trusts_it);
    }
}

INSTANTIATE_TEST_SUITE_P(SslWindowsTrust, ALimitOfARoot, ::testing::Range<std::size_t>(0, 20),
                         [](auto const &one) { return std::string(limits()[one.param].name); });

/**
 * @test The table above holds both answers, in both roles: the limits are read by Windows, and not all alike
 */
TEST(SslWindowsTrust, WindowsReadsTheLimits) {
    ASSERT_EQ(limits().size(), 20u);
    struct {
        std::size_t row;
        bool        server, client;
    } const known[] = {{0, true, true},   {1, true, false},  {2, false, true},  {3, false, false},
                       {4, false, false}, {5, false, false}, {14, false, false}};
    for (auto const &one : known) {
        SCOPED_TRACE(limits()[one.row].name);
        a_windows const here({pki().root}, limits()[one.row].set);
        EXPECT_EQ(a_windows::trusts(pki().server, {pki().issuer}, false), one.server);
        EXPECT_EQ(a_windows::trusts(pki().client, {pki().issuer}, true), one.client);
    }
}

/// OpenSSL's allocations not freed. From one verification to the next OpenSSL keeps some of its own, never more than a few:
/// for each entry of its error queue the names of a file and of a function and a text; in OpenSSL 3.0, the algorithms it
/// looked up, some of which it drops at random. So a case counts over many verifications, and fails from half a block for each.
std::atomic<long> live{0};
std::atomic<long> allocated{0};           ///< OpenSSL's allocations made
std::atomic<long> until_refused{0};       ///< the allocation to refuse, counted from here; 0 for none
std::atomic<bool> refused_since{false};   ///< and all that follow it
std::atomic<int>  refused_of_a_place{-1}; ///< those refused to OpenSSL's ex_data.c, which makes the places; -1: none is

bool
is_refused(char const *file) {
    if (refused_of_a_place >= 0 && file != nullptr && std::strstr(file, "ex_data.c") != nullptr)
        return ++refused_of_a_place > 0;
    if (until_refused <= 0)
        return false;
    if (until_refused == 1 && refused_since)
        return true;
    return --until_refused == 0;
}

void *
counted_malloc(std::size_t size, char const *file, int) {
    void *const block = is_refused(file) ? nullptr : std::malloc(size);
    ++allocated;
    live += block != nullptr ? 1 : 0;
    return block;
}
void *
counted_realloc(void *block, std::size_t size, char const *file, int) {
    void *const moved = is_refused(file) ? nullptr : std::realloc(block, size);
    ++allocated;
    live += block == nullptr && moved != nullptr ? 1 : 0;
    return moved;
}
void
counted_free(void *block, char const *, int) {
    live -= block != nullptr ? 1 : 0;
    std::free(block);
}
/// 1 when OpenSSL took the allocator: asked before main(), before anything allocates through OpenSSL.
int const allocator_taken = CRYPTO_set_mem_functions(counted_malloc, counted_realloc, counted_free);

// =============================================================================
// WHAT A PROGRAM MEETS
// =============================================================================

/**
 * @test Windows adds an authority and nothing else: a server's name, its dates and an authority nobody trusts are refused
 *       with OpenSSL's own codes, in the role each has
 */
TEST(SslWindowsTrust, OpenSslKeepsItsOwnRefusals) {
    a_windows const here({pki().root});
    EXPECT_EQ(client_verifies(pki().server, {pki().issuer}, "elsewhere.example"), (ended{false, X509_V_ERR_HOSTNAME_MISMATCH}));
    for (bool const of_a_client : {false, true}) {
        SCOPED_TRACE(of_a_client ? "a server verifies its client" : "a client verifies its server");
        auto const what     = of_a_client ? kind::client : kind::server;
        auto const verifies = [&](identity const &peer, std::vector<identity> const &sent) {
            return of_a_client ? server_verifies(peer, sent) : client_verifies(peer, sent);
        };
        EXPECT_EQ(verifies(made("localhost", &pki().issuer, what, -100 * day, -day), {pki().issuer}),
                  (ended{false, X509_V_ERR_CERT_HAS_EXPIRED}));
        EXPECT_EQ(verifies(made("localhost", &pki().issuer, what, day, 100 * day), {pki().issuer}),
                  (ended{false, X509_V_ERR_CERT_NOT_YET_VALID}));
        identity const elsewhere = made("another root", nullptr, kind::authority, -day, day);
        windows.asked            = 0;
        EXPECT_EQ(verifies(made("localhost", &elsewhere, what, -day, day), {}), (ended{false, X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY}));
        EXPECT_EQ(windows.asked, 0) << "ROOT names no authority of this peer's: Windows is not asked";
        // The purpose of the peer's own certificate: Windows refuses it for the role, and OpenSSL says which is missing or that nobody
        // trusts it, whichever it reads first. It is never accepted.
        EXPECT_FALSE(verifies(of_a_client ? pki().server : pki().client, {pki().issuer}).completed);
    }
}

/**
 * @test A program's verify callback is called for each certificate of the chain and told no error; the chain it can read
 *       is whole, and ends at ROOT's own copy of the authority
 */
TEST(SslWindowsTrust, AVerifyCallbackReadsAWholeChain) {
    a_windows const here({pki().root});
    static int      calls = 0, errors = 0;
    calls = errors    = 0;
    auto const client = qb::io::ssl::Context::client();
    SSL_CTX_set_verify(client.native(), SSL_VERIFY_PEER, [](int ok, X509_STORE_CTX *) {
        ++calls;
        errors += ok ? 0 : 1;
        return ok;
    });
    auto const server = a_server(pki().server, {pki().issuer});
    handshake  one(client.native(), server.native());
    EXPECT_EQ(one.run(), accepted);
    EXPECT_EQ(windows.searched, 3) << "in ROOT: the names of two issuers, then the root of the chain";
    EXPECT_EQ(windows.asked, 1);
    EXPECT_EQ(calls, 3);
    EXPECT_EQ(errors, 0);
    STACK_OF(X509) *const chain = SSL_get0_verified_chain(one.client.get());
    ASSERT_EQ(sk_X509_num(chain), 3);
    EXPECT_EQ(X509_cmp(sk_X509_value(chain, 2), pki().root.x509.get()), 0);
}

/**
 * @test The root sent too; a root sent as another authority signed it, that authority unknown here; one certificate that
 *       ROOT holds itself: each is what Windows trusts, and is accepted
 */
TEST(SslWindowsTrust, ThePeersOwnCopiesOfARootDoNotHideWindows) {
    {
        a_windows const here({pki().root});
        EXPECT_EQ(client_verifies(pki().server, {pki().issuer, pki().root}), accepted);
        identity const old_root = made("an older root", nullptr, kind::authority, -3000 * day, 3000 * day);
        identity const crossed  = made("qb root", &old_root, kind::authority, -2000 * day, 2000 * day, &pki().root);
        EXPECT_EQ(client_verifies(pki().server, {pki().issuer, crossed}), accepted);
        EXPECT_EQ(server_verifies(pki().client, {pki().issuer, crossed}), accepted);
        // Another certificate of the same authority, its name and its key: the peer's is not what OpenSSL is given.
        identity const reissued = made("qb root", nullptr, kind::authority, -10 * day, 10 * day, &pki().root);
        auto const     client   = qb::io::ssl::Context::client();
        auto const     server   = a_server(pki().server, {pki().issuer, reissued});
        handshake      one(client.native(), server.native());
        EXPECT_EQ(one.run(), accepted);
        STACK_OF(X509) *const chain = SSL_get0_verified_chain(one.client.get());
        ASSERT_GT(sk_X509_num(chain), 0);
        EXPECT_EQ(X509_cmp(sk_X509_value(chain, sk_X509_num(chain) - 1), pki().root.x509.get()), 0);
    }
    identity const alone = made("localhost", nullptr, kind::server, -day, day);
    {
        a_windows const here({alone});
        EXPECT_EQ(client_verifies(alone, {}), accepted);
    }
    a_windows const here({pki().root});
    EXPECT_EQ(client_verifies(alone, {}), (ended{false, X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT}));
}

/// A server and a client of one issuer, with the same dates. end() says how each is judged: by Windows, then by the other end.
struct in_both_roles {
    identity server, client;

    in_both_roles(identity const &issuer, long from, long to)
        : server(made("localhost", &issuer, kind::server, from, to))
        , client(made("a client", &issuer, kind::client, from, to)) {}

    void
    end(ended const &expected, std::vector<identity> const &sent, bool trusted) const {
        for (bool const of_a_client : {false, true}) {
            SCOPED_TRACE(of_a_client ? "a server verifies its client" : "a client verifies its server");
            EXPECT_EQ(a_windows::trusts(of_a_client ? client : server, sent, of_a_client), trusted) << "what Windows says";
            EXPECT_EQ(of_a_client ? server_verifies(client, sent) : client_verifies(server, sent), expected);
        }
    }
};
ended const expired{false, X509_V_ERR_CERT_HAS_EXPIRED};

/// An extension Windows limits the uses of an authority by, and OpenSSL does not read: Microsoft's application policies,
/// here code signing alone.
std::pair<int, std::string>
code_signing_alone() {
    static char const oid[] = "1.3.6.1.4.1.311.21.10";
    static int const  known = OBJ_txt2nid(oid), nid = known != NID_undef ? known : OBJ_create(oid, "qbAppPolicies", "application policies");
    return {nid, "DER:30:0C:30:0A:06:08:2B:06:01:05:05:07:03:03"};
}

/**
 * @test An issuer Windows refuses, and an expired certificate of the same issuer, its name and its key: Windows refuses the
 *       chain through either, one for the issuer and one for a date. OpenSSL goes through the first, whose dates are good:
 *       it is given no authority for it. Whatever Windows refuses the issuer for, wherever the expired one is, whichever of
 *       two issuers it is, in both roles. The same peers are accepted where Windows refuses neither
 */
TEST(SslWindowsTrust, AnExpiredCopyOfARefusedIssuerDoesNotBringItsAuthority) {
    enum way { nothing, uses_by_property, uses_by_extension };
    enum place { sent_last, sent_first, of_windows_alone };
    for (way const why : {nothing, uses_by_property, uses_by_extension})
        for (int const issuers : {1, 2})
            for (int refused_one = 0; refused_one < issuers; ++refused_one) {
                std::vector<identity> chain, twins; // from the root's side
                for (int i = 0; i < issuers; ++i) {
                    identity const by   = i == 0 ? pki().root : chain.back();
                    std::string    name = "issuer " + std::to_string(i);
                    chain.push_back(made(name, &by, kind::authority, -900 * day, 900 * day, nullptr,
                                         why == uses_by_extension && i == refused_one ? std::vector{code_signing_alone()}
                                                                                      : std::vector<std::pair<int, std::string>>{}));
                    twins.push_back(made(name, &by, kind::authority, -1800 * day, -day, &chain.back()));
                }
                in_both_roles const peer(chain.back(), -100 * day, 200 * day);
                identity const     &refused = chain[refused_one], &twin = twins[refused_one];
                for (place const where : {sent_last, sent_first, of_windows_alone}) {
                    SCOPED_TRACE("refused for " + std::to_string(why) + ", issuer " + std::to_string(refused_one) + " of "
                                 + std::to_string(issuers) + ", its expired copy at " + std::to_string(where));
                    std::vector<identity> sent(chain.rbegin(), chain.rend());
                    if (where != of_windows_alone)
                        sent.insert(where == sent_last ? sent.end() : sent.begin(), twin);
                    a_windows const here({pki().root},
                                         why == uses_by_property ? only(refused, purposes(CERT_ENHKEY_USAGE_PROP_ID, {})) : limit{},
                                         where == of_windows_alone ? std::vector{refused, twin} : std::vector{refused});
                    peer.end(why == nothing ? accepted : nobody_trusts_it, sent, why == nothing);
                }
            }
}

/**
 * @test The same of two roots of one name and one key in ROOT, one that Windows stops, by a use or at a date, and one that
 *       is expired
 */
TEST(SslWindowsTrust, AnExpiredCopyOfAStoppedRootDoesNotBringIt) {
    identity const      twin = made("qb root", nullptr, kind::authority, -3000 * day, -day, &pki().root);
    in_both_roles const peer(pki().issuer, -100 * day, 200 * day), late(pki().issuer, -100 * day, -day);
    struct {
        char const *name;
        limit       set;
        bool        trusted;
    } const stops[] = {
        {"nothing", [](PCCERT_CONTEXT) {}, true},
        {"no use", purposes(CERT_ENHKEY_USAGE_PROP_ID, {}), false},
        {"disallowed since yesterday", dated(CERT_DISALLOWED_FILETIME_PROP_ID, -day), false},
        {"what it issued since a year", dated(CERT_NOT_BEFORE_FILETIME_PROP_ID, -365 * day), false},
    };
    for (auto const &stop : stops)
        for (bool const twin_first : {false, true}) {
            SCOPED_TRACE(std::string("the root in date is stopped by ") + stop.name + (twin_first ? ", the expired first" : ""));
            a_windows const here(twin_first ? std::vector{twin, pki().root} : std::vector{pki().root, twin}, only(pki().root, stop.set));
            peer.end(stop.trusted ? accepted : nobody_trusts_it, {pki().issuer}, stop.trusted);
            late.end(stop.trusted ? expired : nobody_trusts_it, {pki().issuer}, false);
        }
}

/**
 * @test One certificate of the chain is out of date, expired or not valid yet. The peer's own is OpenSSL's to refuse, with
 *       its code for a date; an issuer or a root leaves the peer an authority nobody trusts, its own date good or not. A
 *       peer that ROOT holds itself is refused for its date
 */
TEST(SslWindowsTrust, EachDateHasItsCode) {
    enum element { of_the_peer, of_the_issuer, of_the_root };
    struct {
        char const *name;
        long        from, to;
        long        code;
    } const outs[] = {
        {"expired", -100 * day, -day, X509_V_ERR_CERT_HAS_EXPIRED}, {"not valid yet", day, 100 * day, X509_V_ERR_CERT_NOT_YET_VALID}
    };
    for (auto const &out : outs)
        for (element const which : {of_the_peer, of_the_issuer, of_the_root}) {
            SCOPED_TRACE(std::string(which == of_the_peer     ? "the peer's own is "
                                     : which == of_the_issuer ? "the issuer is "
                                                              : "the root is ")
                         + out.name);
            auto const from = [&](element one) {
                return one == which ? out.from : -50 * day;
            };
            auto const to = [&](element one) {
                return one == which ? out.to : 50 * day;
            };
            identity const  root   = made("a root", nullptr, kind::authority, from(of_the_root), to(of_the_root));
            identity const  issuer = made("an issuer", &root, kind::authority, from(of_the_issuer), to(of_the_issuer));
            a_windows const here({root});
            in_both_roles(issuer, from(of_the_peer), to(of_the_peer))
                .end(which == of_the_peer ? ended{false, out.code} : nobody_trusts_it, {issuer}, false);
            if (which != of_the_peer) {
                in_both_roles(issuer, out.from, out.to).end(nobody_trusts_it, {issuer}, false);
                in_both_roles(issuer, -day, day).end({false, X509_V_ERR_SELF_SIGNED_CERT_IN_CHAIN}, {issuer, root}, false);
            }
            // The same root, an authority of the program's: OpenSSL alone judges, and each date has the code it had.
            auto const client = qb::io::ssl::Context::client();
            X509_STORE_add_cert(SSL_CTX_get_cert_store(client.native()), root.x509.get());
            auto const server = a_server(made("localhost", &issuer, kind::server, from(of_the_peer), to(of_the_peer)), {issuer});
            windows.asked     = 0;
            EXPECT_EQ(handshake(client.native(), server.native()).run(), (ended{false, out.code}));
            EXPECT_EQ(windows.asked, 0);
        }
    for (auto const &out : outs) {
        identity const  alone = made("localhost", nullptr, kind::server, out.from, out.to);
        a_windows const here({alone});
        EXPECT_EQ(client_verifies(alone, {}), (ended{false, out.code})) << out.name;
    }
}

/**
 * @test The peer sends an issuer that is out of date, and Windows holds a current certificate of it: Windows accepts the
 *       peer, and OpenSSL, which has the one sent alone, refuses it for that date. It is what it answers where a program
 *       gives it the root alone. In both roles
 */
TEST(SslWindowsTrust, AnIssuerThePeerDidNotRenewIsRefusedForItsDate) {
    struct {
        char const *name;
        long        from, to;
        long        code;
    } const outs[] = {
        {"expired", -900 * day, -day, X509_V_ERR_CERT_HAS_EXPIRED}, {"not valid yet", day, 900 * day, X509_V_ERR_CERT_NOT_YET_VALID}
    };
    for (auto const &out : outs) {
        SCOPED_TRACE(out.name);
        identity const      sent    = made("an issuer", &pki().root, kind::authority, out.from, out.to);
        identity const      current = made("an issuer", &pki().root, kind::authority, -900 * day, 900 * day, &sent);
        in_both_roles const peer(sent, -100 * day, 200 * day);
        a_windows const     here({pki().root}, {}, {current});
        peer.end({false, out.code}, {sent}, true);
        auto const own = qb::io::ssl::Context::adopt(SSL_CTX_new(TLS_client_method()));
        X509_STORE_add_cert(SSL_CTX_get_cert_store(own.native()), pki().root.x509.get());
        SSL_CTX_set_verify(own.native(), SSL_VERIFY_PEER, nullptr);
        auto const server = a_server(peer.server, {sent});
        EXPECT_EQ(handshake(own.native(), server.native()).run(), (ended{false, out.code})) << "with the root alone";
        ERR_clear_error();
        peer.end(accepted, {current}, true);
    }
}

/// A peer whose issuer has two certificates, one signed by `pki().root`, one by `other`: the order they are sent in and
/// their dates, which OpenSSL and Windows choose by, are those of `shape`, 0 to 15. From 8 the first of the two is expired,
/// and OpenSSL passes over it where it can.
struct a_crossed_peer {
    identity              server, client;
    std::vector<identity> sent;
    a_crossed_peer(int shape, identity const &other) {
        long const     from = (shape & 1) != 0 ? 1 : -1, to = (shape & 2) != 0 ? 1 : -1;
        identity const one =
            made("a crossed issuer", &pki().root, kind::authority, (from - 800) * day, (shape & 8) != 0 ? -day : (800 - to) * day);
        identity const two = made("a crossed issuer", &other, kind::authority, (-from - 800) * day, (800 + to) * day, &one);
        server             = made("localhost", &one, kind::server, -day, day);
        client             = made("a client", &one, kind::client, -day, day);
        sent               = (shape & 4) != 0 ? std::vector{two, one} : std::vector{one, two};
    }
};

/// What OpenSSL alone answers a client that holds `pki().root`.
ended
openssl_alone(identity const &peer, std::vector<identity> const &sent) {
    auto const client = qb::io::ssl::Context::adopt(SSL_CTX_new(TLS_client_method()));
    X509_STORE_add_cert(SSL_CTX_get_cert_store(client.native()), pki().root.x509.get());
    SSL_CTX_set_verify(client.native(), SSL_VERIFY_PEER, nullptr);
    return handshake(client.native(), a_server(peer, sent).native()).run();
}

/**
 * @test The peer sends two certificates of its issuer, each signed by another authority. Windows prefers one path and
 *       OpenSSL may take the other: with both authorities in ROOT either is accepted, whatever the order and the dates
 */
TEST(SslWindowsTrust, AnIssuerSignedByTwoAuthoritiesIsAcceptedByEither) {
    identity const other = made("another root", nullptr, kind::authority, -3000 * day, 3000 * day);
    for (int shape = 0; shape < 16; ++shape) {
        SCOPED_TRACE("shape " + std::to_string(shape));
        a_crossed_peer const peer(shape, other);
        {
            a_windows const here({pki().root, other});
            EXPECT_EQ(client_verifies(peer.server, peer.sent), accepted);
            EXPECT_EQ(server_verifies(peer.client, peer.sent), accepted);
        }
        a_windows const here({pki().root}); // one of the two: the path OpenSSL takes decides, here as in a store that holds it
        EXPECT_EQ(client_verifies(peer.server, peer.sent), openssl_alone(peer.server, peer.sent));
    }
}

/**
 * @test The same peer, one of the two authorities being the program's: Windows is not asked, and the answer is OpenSSL's
 *       alone. OpenSSL may take the certificate the program's authority did not sign: it is never given that authority for it
 */
TEST(SslWindowsTrust, AnIssuerTheProgramsAuthoritySignedTooIsOpenSslsToFind) {
    identity const other = made("another root", nullptr, kind::authority, -3000 * day, 3000 * day);
    int            taken = 0;
    for (int shape = 0; shape < 16; ++shape) {
        SCOPED_TRACE("shape " + std::to_string(shape));
        a_crossed_peer const peer(shape, other);
        a_windows const      here({other});
        auto const           client = qb::io::ssl::Context::client();
        X509_STORE_add_cert(SSL_CTX_get_cert_store(client.native()), pki().root.x509.get());
        ended const answer = handshake(client.native(), a_server(peer.server, peer.sent).native()).run();
        EXPECT_EQ(answer, openssl_alone(peer.server, peer.sent));
        EXPECT_EQ(windows.asked, 0);
        taken += answer == accepted ? 1 : 0;
    }
    EXPECT_GT(taken, 0);
    EXPECT_LT(taken, 16);
}

/**
 * @test ROOT holds two authorities of one name: the one that signed the chain is given. The other alone is not enough
 */
TEST(SslWindowsTrust, AnAuthorityIsNotItsName) {
    identity const namesake = made("qb root", nullptr, kind::authority, -3000 * day, 3000 * day);
    {
        a_windows const here({namesake, pki().root});
        EXPECT_EQ(client_verifies(pki().server, {pki().issuer}), accepted);
    }
    a_windows const here({namesake});
    EXPECT_FALSE(a_windows::trusts(pki().server, {pki().issuer}, false));
    EXPECT_EQ(client_verifies(pki().server, {pki().issuer}), nobody_trusts_it);
}

/**
 * @test Only an authority ROOT holds is given: a chain that Windows ends elsewhere adds nothing
 */
TEST(SslWindowsTrust, AnAuthorityOutsideRootIsNotGiven) {
    a_windows const  here({pki().root});
    HCERTSTORE const root = std::exchange(windows.root, ::CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, nullptr));
    ::CertFreeCertificateContext(put(windows.root, made("qb root", nullptr, kind::authority, -day, day).x509.get()));
    EXPECT_TRUE(a_windows::trusts(pki().server, {pki().issuer}, false)) << "the engine still trusts it";
    EXPECT_EQ(client_verifies(pki().server, {pki().issuer}), nobody_trusts_it);
    EXPECT_EQ(windows.asked, 1);
    ::CertCloseStore(std::exchange(windows.root, root), 0);
}

// =============================================================================
// THE PROGRAM'S OWN AUTHORITIES
// =============================================================================

/// The verification alone, as a handshake runs it: the peer's certificate, what it sent, and the connection.
struct verification {
    std::unique_ptr<SSL, decltype(&SSL_free)>                       connection;
    std::unique_ptr<STACK_OF(X509), void (*)(STACK_OF(X509) *)>     sent{sk_X509_new_null(), [](STACK_OF(X509) * all) { sk_X509_free(all); }};
    std::unique_ptr<X509_STORE_CTX, decltype(&X509_STORE_CTX_free)> check{X509_STORE_CTX_new(), &X509_STORE_CTX_free};

    verification(SSL_CTX *ctx, identity const &peer, std::vector<identity> const &others)
        : connection(SSL_new(ctx), &SSL_free) {
        for (auto const &one : others)
            sk_X509_push(sent.get(), one.x509.get());
        X509_STORE_CTX_init(check.get(), SSL_CTX_get_cert_store(ctx), peer.x509.get(), sent.get());
        X509_STORE_CTX_set_ex_data(check.get(), SSL_get_ex_data_X509_STORE_CTX_idx(), connection.get());
        X509_STORE_CTX_set_default(check.get(), "ssl_server");
        X509_VERIFY_PARAM_set1(X509_STORE_CTX_get0_param(check.get()), SSL_get0_param(connection.get()));
    }
    /// The peer is a client, which a server verifies.
    void
    of_a_client() const {
        SSL_set_accept_state(connection.get());
        X509_VERIFY_PARAM_set_purpose(X509_STORE_CTX_get0_param(check.get()), X509_PURPOSE_SSL_CLIENT);
        X509_VERIFY_PARAM_set_trust(X509_STORE_CTX_get0_param(check.get()), X509_TRUST_SSL_CLIENT);
    }
    void
    at(std::time_t when) const {
        X509_VERIFY_PARAM_set_time(X509_STORE_CTX_get0_param(check.get()), when);
    }
    int
    run() const {
        X509_verify_cert(check.get());
        return X509_STORE_CTX_get_error(check.get());
    }
};

/**
 * @test A chain that ends at an authority of the program's own is verified as before: no store opened, no search, no
 *       question to Windows. In both roles, the issuer sent or held.
 */
TEST(SslWindowsTrust, TheProgramsAuthoritiesAnswerFirst) {
    a_windows const here({pki().root}, limits()[5].set); // disallowed: had Windows been asked, it would refuse
    for (bool const of_a_client : {false, true})
        for (bool const issuer_sent : {true, false}) {
            SCOPED_TRACE(std::string(of_a_client ? "a server verifies" : "a client verifies")
                         + (issuer_sent ? ", issuer sent" : ", issuer held"));
            auto client = of_a_client ? qb::io::ssl::Context::adopt(SSL_CTX_new(TLS_client_method())) : qb::io::ssl::Context::client();
            auto server = a_server(pki().server, of_a_client || issuer_sent ? std::vector{pki().issuer} : std::vector<identity>{});
            if (of_a_client) {
                show(client.native(), pki().client, issuer_sent ? std::vector{pki().issuer} : std::vector<identity>{});
                server.trust_system().verify(qb::io::ssl::VerifyMode::peer_require);
            }
            X509_STORE *const own = SSL_CTX_get_cert_store(of_a_client ? server.native() : client.native());
            X509_STORE_add_cert(own, pki().root.x509.get());
            if (!issuer_sent)
                X509_STORE_add_cert(own, pki().issuer.x509.get());
            EXPECT_EQ(handshake(client.native(), server.native()).run(of_a_client), accepted);
        }
    // An issuer that the program made an anchor of its own (X509_V_FLAG_PARTIAL_CHAIN) ends the chain as well.
    auto const client = qb::io::ssl::Context::client();
    auto const server = a_server(pki().server, {});
    X509_STORE_add_cert(SSL_CTX_get_cert_store(client.native()), pki().issuer.x509.get());
    X509_VERIFY_PARAM_set_flags(SSL_CTX_get0_param(client.native()), X509_V_FLAG_PARTIAL_CHAIN);
    EXPECT_EQ(handshake(client.native(), server.native()).run(), accepted);
    // So does one above an issuer the peer sent.
    identity const middle = made("a middle issuer", &pki().issuer, kind::authority, -day, day);
    auto const     longer = a_server(made("localhost", &middle, kind::server, -day, day), {middle});
    EXPECT_EQ(handshake(client.native(), longer.native()).run(), accepted);
    EXPECT_EQ(windows.asked, 0);
    EXPECT_EQ(windows.searched, 0);
    EXPECT_EQ(windows.opened, 0);
}

/**
 * @test Two certificates of one issuer that an authority of the program's signed, one of them expired, sent in either order,
 *       with that authority's own as another signed it, unknown here: OpenSSL goes through the current one and finds the
 *       authority as it did, and Windows is not asked. In both roles, whether OpenSSL looks at the authorities first or at the
 *       certificates sent
 */
TEST(SslWindowsTrust, AnExpiredIssuerSentTooStillLeadsToTheProgramsAuthority) {
    a_windows const     here({pki().root});
    identity const      own     = made("an authority of the program's", nullptr, kind::authority, -90 * day, 90 * day);
    identity const      current = made("its issuer", &own, kind::authority, -day, 90 * day);
    identity const      old     = made("its issuer", &own, kind::authority, -60 * day, -day, &current);
    identity const      unknown = made("an unknown authority", nullptr, kind::authority, -90 * day, 90 * day);
    identity const      cross   = made("an authority of the program's", &unknown, kind::authority, -day, 90 * day, &own);
    in_both_roles const peer(current, -day, day);
    auto const          client = qb::io::ssl::Context::client();
    X509_STORE_add_cert(SSL_CTX_get_cert_store(client.native()), own.x509.get());
    for (bool const of_a_client : {false, true})
        for (bool const the_sent_first : {false, true})
            for (bool const the_expired_first : {false, true}) {
                SCOPED_TRACE(std::string(of_a_client ? "a server verifies" : "a client verifies")
                             + (the_sent_first ? ", the certificates sent looked at first" : "")
                             + (the_expired_first ? ", the expired one sent first" : ""));
                verification const one(client.native(), of_a_client ? peer.client : peer.server,
                                       the_expired_first ? std::vector{old, current, cross} : std::vector{current, old, cross});
                if (of_a_client)
                    one.of_a_client();
                if (the_sent_first)
                    X509_VERIFY_PARAM_clear_flags(X509_STORE_CTX_get0_param(one.check.get()), X509_V_FLAG_TRUSTED_FIRST);
                EXPECT_EQ(one.run(), X509_V_OK);
            }
    EXPECT_EQ(windows.asked, 0);
}

/// A lookup among the program's authorities that counts the names it is asked for, and holds nothing.
int
counting_lookup(X509_STORE *store) {
    static int asked = 0;
    if (store == nullptr)
        return std::exchange(asked, 0);
    static X509_LOOKUP_METHOD *const method = [] {
        X509_LOOKUP_METHOD *const made = X509_LOOKUP_meth_new("counts");
        X509_LOOKUP_meth_set_get_by_subject(made, [](X509_LOOKUP *, X509_LOOKUP_TYPE, auto *, X509_OBJECT *) { return ++asked, 0; });
        return made;
    }();
    X509_STORE_add_lookup(store, method);
    return 0;
}

/**
 * @test A verification that ends at an authority of the program's own makes the searches it made, however many issuers the
 *       peer sent. What OpenSSL allocates on top is one list of those; and, where it allocates to compare two certificates,
 *       as 3.0.2 does, the three comparisons made for each
 */
TEST(SslWindowsTrust, TheProgramsAuthoritiesCostWhatTheyDid) {
    ASSERT_EQ(allocator_taken, 1);
    a_windows const here({pki().root});
    identity const  direct = made("localhost", &pki().root, kind::server, -day, day);
    identity const  middle = made("a middle issuer", &pki().issuer, kind::authority, -day, day);
    identity const  behind = made("localhost", &middle, kind::server, -day, day);
    auto const      client = qb::io::ssl::Context::client();
    X509_STORE     *store  = SSL_CTX_get_cert_store(client.native());
    X509_STORE_add_cert(store, pki().root.x509.get());
    counting_lookup(store);
    auto const search = X509_STORE_get_get_issuer(store);
    ASSERT_NE(search, nullptr);
    auto const spent = [&](identity const &peer, std::vector<identity> const &sent, bool with) {
        X509_STORE_set_get_issuer(store, with ? search : nullptr);
        verification const one(client.native(), peer, sent);
        counting_lookup(nullptr);
        long const before = allocated;
        EXPECT_EQ(one.run(), X509_V_OK);
        long const after = allocated;
        return std::pair{after - before, counting_lookup(nullptr)};
    };
    struct {
        identity              peer;
        std::vector<identity> sent;
        int                   searches; // that the store's memory does not answer
    } const peers[]    = {{direct, {}, 0}, {pki().server, {pki().issuer}, 1}, {behind, {middle, pki().issuer}, 2}};
    long const unspent = allocated;
    EXPECT_EQ(X509_check_issued(pki().issuer.x509.get(), pki().server.x509.get()), X509_V_OK);
    long const                                                        a_comparison = allocated - unspent;
    std::unique_ptr<STACK_OF(X509), void (*)(STACK_OF(X509) *)> const some{sk_X509_new_null(), [](STACK_OF(X509) * all) { sk_X509_free(all); }};
    sk_X509_push(some.get(), pki().issuer.x509.get());
    long const unlisted = allocated;
    sk_X509_pop_free(X509_chain_up_ref(some.get()), X509_free);
    long const a_list = allocated - unlisted;
    for (auto const &one : peers) {
        SCOPED_TRACE(std::to_string(one.sent.size()) + " issuers sent");
        for (bool const with : {false, true}) // what OpenSSL reads of a certificate once
            spent(one.peer, one.sent, with);
        auto const before = spent(one.peer, one.sent, false);
        EXPECT_EQ(before.second, one.searches);
        auto const now = spent(one.peer, one.sent, true);
        EXPECT_EQ(now.second, before.second);
        EXPECT_LE(now.first, before.first + (one.sent.empty() ? 0 : a_list) + 3 * a_comparison * static_cast<long>(one.sent.size()));
    }
    EXPECT_EQ(windows.opened + windows.searched + windows.asked, 0);
}

/**
 * @test A long chain that ends at an authority of the program's own, sent in the worst order: the comparisons made to look
 *       ahead are fewer than OpenSSL's own
 */
TEST(SslWindowsTrust, ALongChainOfTheProgramsIsReadOnce) {
    a_windows const       here({pki().root});
    std::vector<identity> sent;
    identity const        top = made("an authority of the program", nullptr, kind::authority, -day, day);
    for (int i = 0; i < 80; ++i)
        sent.push_back(made("issuer " + std::to_string(i), sent.empty() ? &top : &sent.back(), kind::authority, -day, day));
    identity const peer = made("localhost", &sent.back(), kind::server, -day, day);
    static long    compared;
    auto const     client = qb::io::ssl::Context::client();
    X509_STORE    *store  = SSL_CTX_get_cert_store(client.native());
    X509_STORE_add_cert(store, top.x509.get());
    X509_STORE_set_check_issued(store, [](X509_STORE_CTX *, auto *of, auto *issuer) {
        ++compared;
        return X509_check_issued(issuer, of) == X509_V_OK ? 1 : 0;
    });
    auto const search  = X509_STORE_get_get_issuer(store);
    auto const made_by = [&](bool with) {
        X509_STORE_set_get_issuer(store, with ? search : nullptr);
        verification const one(client.native(), peer, sent);
        compared = 0;
        EXPECT_EQ(one.run(), X509_V_OK);
        return compared;
    };
    long const alone = made_by(false), ours = made_by(true);
    EXPECT_GT(alone, 80 * 80 / 2);
    EXPECT_LE(ours, 3 * alone);
    EXPECT_EQ(windows.asked, 0);
}

/**
 * @test An issuer the program holds and does not trust by itself leads to an authority of Windows'
 */
TEST(SslWindowsTrust, AnIssuerTheProgramHoldsLeadsToWindows) {
    a_windows const here({pki().root});
    auto const      server = a_server(pki().server, {});
    auto const      client = qb::io::ssl::Context::client();
    EXPECT_EQ(handshake(client.native(), server.native()).run(), nobody_trusts_it);
    X509_STORE_add_cert(SSL_CTX_get_cert_store(client.native()), pki().issuer.x509.get());
    EXPECT_EQ(handshake(client.native(), server.native()).run(), accepted);
}

/**
 * @test Where the environment names OpenSSL's locations they are trusted alone; and a search of the program's own is kept
 */
TEST(SslWindowsTrust, WhatTheProgramNamedStands) {
    a_windows const here({pki().root});
    for (char const *const name : {X509_get_default_cert_file_env(), X509_get_default_cert_dir_env()}) {
        SCOPED_TRACE(name);
        ::_putenv_s(name, "nowhere");
        auto const client = qb::io::ssl::Context::client();
        EXPECT_EQ(X509_STORE_get_get_issuer(SSL_CTX_get_cert_store(client.native())), nullptr);
        EXPECT_EQ(client_verifies(pki().server, {pki().issuer}), nobody_trusts_it);
        ::_putenv_s(name, "");
    }
    EXPECT_EQ(windows.searched, 0);
    auto              context = qb::io::ssl::Context::adopt(SSL_CTX_new(TLS_client_method()));
    X509_STORE *const store   = SSL_CTX_get_cert_store(context.native());
    X509_STORE_set_get_issuer(store, [](X509 **, X509_STORE_CTX *, auto *) { return 0; });
    auto const own = X509_STORE_get_get_issuer(store);
    context.trust_system();
    EXPECT_TRUE(context.ok());
    EXPECT_EQ(X509_STORE_get_get_issuer(store), own);
}

/**
 * @test A program that sets a cleanup of its own on the store, before or after the system's authorities: it is kept and
 *       called, Windows answers, and nothing of a verification is left
 */
TEST(SslWindowsTrust, AProgramsOwnCleanupChangesNothing) {
    a_windows const here({pki().root});
    static int      cleaned;
    auto const      own = [](X509_STORE_CTX *) {
        return ++cleaned;
    };
    for (bool const before : {true, false}) {
        SCOPED_TRACE(before ? "set before" : "set after");
        auto              context = qb::io::ssl::Context::adopt(SSL_CTX_new(TLS_client_method()));
        X509_STORE *const store   = SSL_CTX_get_cert_store(context.native());
        if (before)
            X509_STORE_set_cleanup(store, own);
        context.trust_system();
        if (!before)
            X509_STORE_set_cleanup(store, own);
        auto const verified = [&] {
            return verification(context.native(), pki().server, {pki().issuer}).run();
        };
        // OpenSSL's error queue fills up here: it keeps the names of a file and of a function, and a text, for each of its entries.
        for (int i = 0; i < 20; ++i)
            EXPECT_EQ(verified(), X509_V_OK);
        ERR_clear_error();
        long const held = live;
        cleaned         = 0;
        for (int i = 0; i < 50; ++i)
            EXPECT_EQ(verified(), X509_V_OK);
        ERR_clear_error();
        EXPECT_EQ(cleaned, 50);
        EXPECT_LT(live - held, 25);
    }
}

/// A verify function a program can give its store (X509_STORE_set_verify()): OpenSSL's own names the certificates it reads.
int
names_no_certificate(X509_STORE_CTX *) {
    return 1;
}

/**
 * @test What Windows answered is for one verification. A program that verifies again with the same X509_STORE_CTX has Windows
 *       asked again, the same question or not. Where OpenSSL looks among the certificates sent first, and starts elsewhere
 *       than at the peer's, an answer is still for one certificate, what was sent with it, one role and one date. The
 *       answers that are dropped are given back
 */
TEST(SslWindowsTrust, AnAnswerIsForOneVerification) {
    auto const again = [](verification const &one) {
        X509_STORE_CTX_set0_verified_chain(one.check.get(), nullptr);
        X509_STORE_CTX_set_error(one.check.get(), X509_V_OK);
        return one.run();
    };
    auto const        client  = qb::io::ssl::Context::client();
    constexpr int     nobody  = X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY;
    identity const    young   = made("localhost", &pki().issuer, kind::server, -day, day);
    identity const    refused = made("qb issuer", &pki().root, kind::authority, -day, day, &pki().issuer, {code_signing_alone()});
    identity const    brief   = made("an issuer", &pki().root, kind::authority, -day, 10 * day);
    identity const    lasting = made("an issuer", &pki().root, kind::authority, -2 * day, 90 * day, &brief, {code_signing_alone()});
    identity const    peer    = made("localhost", &brief, kind::server, -day, 90 * day);
    std::time_t const now     = std::time(nullptr);
    for (bool const the_sent_first : {false, true}) {
        SCOPED_TRACE(the_sent_first ? "the certificates sent are looked at first" : "the authorities are looked at first");
        auto const set = [&](verification const &one) {
            if (the_sent_first)
                X509_VERIFY_PARAM_clear_flags(X509_STORE_CTX_get0_param(one.check.get()), X509_V_FLAG_TRUSTED_FIRST);
        };
        auto const all = [&] {
            {
                a_windows const    here({pki().root}, dated(CERT_NOT_BEFORE_FILETIME_PROP_ID, -10 * day)); // no peer issued since then
                verification const one(client.native(), pki().server, {pki().issuer});
                set(one);
                EXPECT_EQ(one.run(), X509_V_OK);
                X509_STORE_CTX_set_cert(one.check.get(), young.x509.get());
                EXPECT_EQ(again(one), nobody) << "another certificate";
                X509_STORE_CTX_set_cert(one.check.get(), pki().server.x509.get());
                EXPECT_EQ(again(one), X509_V_OK);
                std::unique_ptr<STACK_OF(X509), void (*)(STACK_OF(X509) *)> const others{sk_X509_new_null(), [](STACK_OF(X509) * some) {
                                                                                             sk_X509_free(some);
                                                                                         }};
                sk_X509_push(others.get(), refused.x509.get());
                X509_STORE_CTX_set0_untrusted(one.check.get(), others.get());
                EXPECT_EQ(again(one), nobody) << "other certificates sent";
                X509_STORE_CTX_set0_untrusted(one.check.get(), one.sent.get());
                EXPECT_EQ(again(one), X509_V_OK);
                sk_X509_set(one.sent.get(), 0, refused.x509.get());
                EXPECT_EQ(again(one), nobody) << "another certificate in the same list";
            }
            {
                a_windows const    here({pki().root}, purposes(CERT_ENHKEY_USAGE_PROP_ID, {szOID_PKIX_KP_CLIENT_AUTH}));
                verification const one(client.native(), pki().client, {pki().issuer});
                set(one);
                one.of_a_client();
                EXPECT_EQ(one.run(), X509_V_OK);
                SSL_set_connect_state(one.connection.get());
                EXPECT_EQ(again(one), nobody) << "another role";
            }
            // Two certificates of one issuer: Windows takes the first while it lasts, and refuses the second.
            a_windows const    here({pki().root});
            verification const one(client.native(), peer, {brief, lasting});
            set(one);
            EXPECT_EQ(one.run(), X509_V_OK);
            one.at(now + 30 * day);
            EXPECT_EQ(again(one), nobody) << "another date";
        };
        for (int i = 0; i < 5; ++i)
            all();
        ERR_clear_error();
        long const held = live;
        for (int i = 0; i < 20; ++i)
            all();
        ERR_clear_error();
        EXPECT_LT(live - held, 10) << "the answers that were dropped";
    }
    // The same question, and an administrator removed the authority in between, or added it.
    for (bool const verify_function : {false, true}) {
        SCOPED_TRACE(verify_function ? "a verify function of the program's" : "OpenSSL's verify function");
        auto const asks = qb::io::ssl::Context::client();
        if (verify_function)
            X509_STORE_set_verify(SSL_CTX_get_cert_store(asks.native()), names_no_certificate);
        verification const one(asks.native(), pki().server, {pki().issuer});
        {
            a_windows const without({});
            EXPECT_EQ(one.run(), nobody);
        }
        X509_STORE_CTX_set0_verified_chain(one.check.get(), nullptr);
        X509_STORE_CTX_set_error(one.check.get(), X509_V_OK);
        a_windows const here({pki().root});
        EXPECT_EQ(one.run(), X509_V_OK);
        EXPECT_EQ(windows.asked, 1);
        PCCERT_CONTEXT const root = ::CertEnumCertificatesInStore(windows.root, nullptr);
        ASSERT_NE(root, nullptr);
        EXPECT_TRUE(::CertDeleteCertificateFromStore(root)); // gives the context back too
        EXPECT_EQ(again(one), nobody) << "the same question, later";
    }
}

/**
 * @test One X509_STORE_CTX for two chains, or for one chain at two dates: each verification asks Windows and has its own
 *       answer, whichever came first. So where the two chains end at one root, where the two verifications end on the same
 *       certificate, and where the store has a verify function of the program's
 */
TEST(SslWindowsTrust, OneContextVerifiesTwoChainsAndTwoDates) {
    a_windows const here({pki().root});
    identity const  barred       = made("a barred issuer", &pki().root, kind::authority, -day, 90 * day, nullptr, {code_signing_alone()});
    identity const  barred_twin  = made("qb issuer", &pki().root, kind::authority, -day, 90 * day, &pki().issuer, {code_signing_alone()});
    identity const  brief        = made("a brief issuer", &pki().root, kind::authority, -day, 10 * day);
    identity const  under_barred = made("localhost", &barred, kind::server, -day, 90 * day);
    identity const  under_brief  = made("localhost", &brief, kind::server, -day, 90 * day);
    identity const  short_lived  = made("localhost", &pki().issuer, kind::server, -day, 10 * day);
    constexpr int   nobody       = X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY;
    struct question {
        identity const &peer, &issuer;
        long            when; // from now; 0: no date chosen
        int             code;
        bool            on_the_peer; // the certificate OpenSSL ends on: the peer's, or its issuer
    };
    struct {
        char const *name;
        question    one, other;
    } const pairs[] = {
        {"two chains to one root", {pki().server, pki().issuer, 0, X509_V_OK, true}, {under_barred, barred, 0, nobody, false}},
        {"one peer, two certificates of its issuer",
         {pki().server, pki().issuer, 0, X509_V_OK, true},
         {pki().server, barred_twin, 0, nobody, false}},
        {"one chain, today and when its issuer is out of date",
         {under_brief, brief, 0, X509_V_OK, true},
         {under_brief, brief, 30 * day, nobody, false}},
        {"one chain at two dates the program chose",
         {under_brief, brief, 5 * day, X509_V_OK, true},
         {under_brief, brief, 30 * day, nobody, false}},
        {"one chain that ends on the peer's certificate at both dates",
         {short_lived, pki().issuer, 0, X509_V_OK, true},
         {short_lived, pki().issuer, 30 * day, X509_V_ERR_CERT_HAS_EXPIRED, true}},
        {"two peers refused on one issuer's certificate",
         {under_barred, barred, 0, nobody, false},
         {made("localhost", &barred, kind::server, -day, 90 * day), barred, 0, nobody, false}},
    };
    for (bool const verify_function : {false, true})
        for (bool const the_sent_first : {false, true})
            for (auto const &pair : pairs)
                for (bool const swapped : {false, true}) {
                    SCOPED_TRACE(std::string(pair.name) + (swapped ? ", the other first" : "")
                                 + (the_sent_first ? ", the certificates sent looked at first" : "")
                                 + (verify_function ? ", a verify function of the program's" : ""));
                    if (verify_function && pair.other.code == X509_V_ERR_CERT_HAS_EXPIRED)
                        continue; // that function reads no date
                    auto const client = qb::io::ssl::Context::client();
                    if (verify_function)
                        X509_STORE_set_verify(SSL_CTX_get_cert_store(client.native()), names_no_certificate);
                    verification const one(client.native(), pair.one.peer, {});
                    auto *const        check = one.check.get();
                    auto *const        param = X509_STORE_CTX_get0_param(check);
                    if (the_sent_first)
                        X509_VERIFY_PARAM_clear_flags(param, X509_V_FLAG_TRUSTED_FIRST);
                    windows.asked = 0;
                    for (int turn = 0; turn < 4; ++turn) {
                        SCOPED_TRACE("verification " + std::to_string(turn + 1));
                        question const &asked = ((turn % 2 != 0) != swapped) ? pair.other : pair.one;
                        X509_STORE_CTX_set0_verified_chain(check, nullptr);
                        X509_STORE_CTX_set_error(check, X509_V_OK);
                        X509_STORE_CTX_set_cert(check, asked.peer.x509.get());
                        while (sk_X509_num(one.sent.get()) > 0)
                            sk_X509_pop(one.sent.get());
                        sk_X509_push(one.sent.get(), asked.issuer.x509.get());
                        if (asked.when != 0)
                            one.at(std::time(nullptr) + asked.when);
                        else
                            X509_VERIFY_PARAM_clear_flags(param, X509_V_FLAG_USE_CHECK_TIME);
                        EXPECT_EQ(one.run(), asked.code);
                        EXPECT_EQ(windows.asked, turn + 1);
                        X509 const *const ended_on = X509_STORE_CTX_get_current_cert(check);
                        if (!verify_function || asked.code != X509_V_OK) // that function names none
                            EXPECT_EQ(ended_on, (asked.on_the_peer ? asked.peer : asked.issuer).x509.get());
                    }
                    ERR_clear_error();
                }
    // The first is the program's own authority's, by an issuer that was sent; the second is Windows'. Nothing tells the end of
    // the first but the question.
    auto const     client = qb::io::ssl::Context::client();
    identity const own    = made("an authority of the program's", nullptr, kind::authority, -day, day);
    identity const middle = made("an issuer of the program's", &own, kind::authority, -day, day);
    identity const its    = made("localhost", &middle, kind::server, -day, day);
    X509_STORE_add_cert(SSL_CTX_get_cert_store(client.native()), own.x509.get());
    X509_STORE_set_verify(SSL_CTX_get_cert_store(client.native()), names_no_certificate);
    verification const one(client.native(), its, {middle});
    windows.asked = 0;
    EXPECT_EQ(one.run(), X509_V_OK);
    EXPECT_EQ(windows.asked, 0);
    X509_STORE_CTX_set0_verified_chain(one.check.get(), nullptr);
    X509_STORE_CTX_set_cert(one.check.get(), pki().server.x509.get());
    sk_X509_set(one.sent.get(), 0, pki().issuer.x509.get());
    EXPECT_EQ(one.run(), X509_V_OK);
    EXPECT_EQ(windows.asked, 1);
}

/**
 * @test A root that names another serial number as its issuer's: Windows takes it, and OpenSSL, which does not see it as its
 *       own issuer, searches above it. Windows is asked once, and the peer is refused with the code it gets when the program
 *       holds that root, 2 or 31 by OpenSSL's version
 */
TEST(SslWindowsTrust, ARootThatIsNotItsOwnIssuerIsAskedForOnce) {
    for (auto const *const identifier : {"DER:30:03:82:01:63", "DER:30:09:80:04:01:02:03:04:82:01:63"}) { // the serial, the key too
        SCOPED_TRACE(identifier);
        identity const root         = made("a root that names another", nullptr, kind::authority, -day, day, nullptr,
                                           {{NID_subject_key_identifier, "DER:04:04:01:02:03:04"}, {NID_authority_key_identifier, identifier}});
        identity const peer         = made("localhost", &root, kind::server, -day, day);
        int            from_windows = X509_V_OK, from_the_program = X509_V_OK;
        for (bool const the_programs : {true, false}) {
            a_windows const here({the_programs ? pki().root : root});
            EXPECT_EQ(a_windows::trusts(peer, {}, false), !the_programs);
            auto const client = qb::io::ssl::Context::client();
            if (the_programs)
                X509_STORE_add_cert(SSL_CTX_get_cert_store(client.native()), root.x509.get());
            windows.asked                                    = 0;
            (the_programs ? from_the_program : from_windows) = verification(client.native(), peer, {}).run();
            EXPECT_EQ(windows.asked, the_programs ? 0 : 1); // ROOT holds nothing by that name: 0
        }
        EXPECT_NE(from_windows, X509_V_OK);
        EXPECT_EQ(from_windows, from_the_program);
    }
}

/**
 * @test Windows is asked once for a peer that sends certificates of its own by the root's name: one that signed itself, which OpenSSL does not
 * take for the root; a line of certificates by that name, each of which it tries to go on from again, under a root it does not see as its own
 * issuer. Both ways OpenSSL can look: the authorities first or the certificates sent
 */
TEST(SslWindowsTrust, CertificatesByTheRootsNameAskWindowsNoMore) {
    auto const by_key = [](int own, int issuers) {
        auto const byte = [](int one) {
            return "0" + std::to_string(one);
        };
        return std::vector<std::pair<int, std::string>>{
            {NID_subject_key_identifier, "DER:04:01:" + byte(own)}, {NID_authority_key_identifier, "DER:30:03:80:01:" + byte(issuers)}
        };
    };
    identity const root   = made("a root", nullptr, kind::authority, -day, day, nullptr, by_key(1, 1));
    identity const issuer = made("its issuer", &root, kind::authority, -day, day, nullptr, by_key(2, 1));
    identity const lured  = made("its issuer", &root, kind::authority, -day, day, &issuer, by_key(2, 3));
    identity const alike  = made("a root", nullptr, kind::authority, -day, day, nullptr, {{NID_subject_key_identifier, "DER:04:01:03"}});
    identity const odd =
        made("an odd root", nullptr, kind::authority, -day, day, nullptr, {{NID_authority_key_identifier, "DER:30:03:82:01:63"}});
    identity const        below = made("the odd root's issuer", &odd, kind::authority, -day, day);
    identity const        off   = made("the odd root's issuer", &odd, kind::authority, -day, day, &below, by_key(9, 4));
    identity const        peer  = made("localhost", &issuer, kind::server, -day, day);
    identity const        under = made("localhost", &below, kind::server, -day, day);
    std::vector<identity> line{off};
    for (int key = 4; key < 9; ++key)
        line.push_back(made("an odd root", nullptr, kind::authority, -day, day, nullptr, by_key(key, key + 1)));
    line.push_back(below);
    for (bool const the_sent_first : {false, true})
        for (bool const in_a_line : {false, true}) {
            SCOPED_TRACE(std::string(in_a_line ? "a line of certificates by the root's name" : "one certificate by the root's name")
                         + (the_sent_first ? ", the certificates sent looked at first" : ""));
            a_windows const             here({in_a_line ? odd : root});
            std::vector<identity> const sent = in_a_line ? line : std::vector{lured, alike, issuer};
            ASSERT_TRUE(a_windows::trusts(in_a_line ? under : peer, sent, false));
            auto const         client = qb::io::ssl::Context::client();
            verification const one(client.native(), in_a_line ? under : peer, sent);
            if (the_sent_first)
                X509_VERIFY_PARAM_clear_flags(X509_STORE_CTX_get0_param(one.check.get()), X509_V_FLAG_TRUSTED_FIRST);
            windows.asked = 0;
            EXPECT_NE(one.run(), X509_V_OK);
            EXPECT_EQ(windows.asked, 1);
        }
}

/**
 * @test An authority the program names is added to those Windows trusts, whichever of the two the context was given first
 *       and however the program gave its own: OpenSSL's default locations do the same elsewhere. What Windows refuses stays
 *       refused. A context that loaded no authority of the system's trusts the program's alone, whatever its peer sends, and
 *       never comes to Windows; the client the TLS page gives for that is one
 */
TEST(SslWindowsTrust, AnAuthorityOfTheProgramsIsAddedToWindowsUnlessItIsAlone) {
    using qb::io::ssl::Context;
    using qb::io::ssl::TlsVersion;
    using qb::io::ssl::VerifyMode;
    identity const  own     = made("an authority of the program's", nullptr, kind::authority, -day, day);
    identity const  stopped = made("an authority Windows stopped", nullptr, kind::authority, -day, day);
    a_file_of const file(own.x509.get());
    a_windows const here({pki().root, stopped}, only(stopped, dated(CERT_DISALLOWED_FILETIME_PROP_ID, -day)));
    auto const      a_client = [] {
        return Context::adopt(SSL_CTX_new(TLS_client_method()));
    };
    auto const its_clients = [] {
        return a_server(pki().server, {pki().issuer});
    };
    struct {
        char const              *name;
        std::function<Context()> made;
        bool                     adds, serves;
    } const ways[] = {
        {"client(), trust()", [&] { return Context::client().trust(file.path()); }, true, false},
        {"client(), OpenSSL's own call on the context",
         [&] {
             auto context = Context::client();
             EXPECT_EQ(SSL_CTX_load_verify_locations(context.native(), file.path().c_str(), nullptr), 1);
             return context;
         },
         true, false},
        {"client(), the certificate added to its store",
         [&] {
             auto context = Context::client();
             EXPECT_EQ(X509_STORE_add_cert(SSL_CTX_get_cert_store(context.native()), own.x509.get()), 1);
             return context;
         },
         true, false},
        {"client(), load_ca_certificates()",
         [&] {
             auto context = Context::client();
             EXPECT_TRUE(qb::io::ssl::load_ca_certificates(context.native(), file.path()));
             return context;
         },
         true, false},
        {"a raw context, trust_system() then trust()", [&] { return a_client().trust_system().trust(file.path()).verify(VerifyMode::peer); },
         true, false},
        {"a raw context, trust() then trust_system()", [&] { return a_client().trust(file.path()).trust_system().verify(VerifyMode::peer); },
         true, false},
        {"a server, trust() then trust_system()",
         [&] { return its_clients().trust(file.path()).trust_system().verify(VerifyMode::peer_require); }, true, true},
        {"the file alone, as the TLS page writes it",
         [&] {
             return Context::adopt(SSL_CTX_new(TLS_client_method())).min_version(TlsVersion::v1_2).trust(file.path()).verify(VerifyMode::peer);
         },
         false, false},
        {"a raw context, the file and OpenSSL's default locations by OpenSSL's own calls",
         [&] {
             auto context = a_client();
             EXPECT_EQ(SSL_CTX_set_default_verify_paths(context.native()), 1);
             EXPECT_EQ(SSL_CTX_load_verify_locations(context.native(), file.path().c_str(), nullptr), 1);
             return context.verify(VerifyMode::peer);
         },
         false, false},
        {"client(), its store replaced",
         [&] {
             auto        context = Context::client();
             X509_STORE *store   = X509_STORE_new();
             EXPECT_EQ(X509_STORE_add_cert(store, own.x509.get()), 1);
             SSL_CTX_set_cert_store(context.native(), store); // which takes it
             return context;
         },
         false, false},
        {"a server, trust()", [&] { return its_clients().trust(file.path()).verify(VerifyMode::peer_require); }, false, true},
    };
    for (auto const &way : ways) {
        SCOPED_TRACE(way.name);
        auto const judges = way.made();
        ASSERT_TRUE(judges.ok()) << judges.error();
        auto const verdict = [&](identity const &authority, std::vector<identity> const &sent) {
            identity const shown = made("localhost", &authority, way.serves ? kind::client : kind::server, -day, day);
            auto const peer = way.serves ? Context::adopt(SSL_CTX_new(TLS_client_method())) : Context::adopt(SSL_CTX_new(TLS_server_method()));
            show(peer.native(), shown, sent);
            windows.opened = windows.searched = windows.asked = 0;
            auto const end = way.serves ? handshake(peer.native(), judges.native()).run(true) : handshake(judges.native(), peer.native()).run();
            ERR_clear_error();
            return end;
        };
        EXPECT_EQ(verdict(own, {}), accepted) << "the program's own";
        EXPECT_EQ(windows.asked, 0);
        EXPECT_EQ(verdict(pki().issuer, {pki().issuer}), way.adds ? accepted : nobody_trusts_it) << "what Windows alone trusts";
        EXPECT_EQ(windows.asked, way.adds ? 1 : 0);
        EXPECT_EQ(verdict(stopped, {}), nobody_trusts_it) << "what Windows refuses";
        EXPECT_EQ(windows.asked, way.adds ? 2 : 0) << "OpenSSL searches twice for the issuer of a peer that sent none";
        if (!way.adds) {
            EXPECT_EQ(windows.opened + windows.searched, 0);
        }
    }
}

/**
 * @test The chain OpenSSL builds for a certificate this side sends asks Windows nothing and sends what it did
 */
TEST(SslWindowsTrust, TheChainOfThisSideIsNotCompleted) {
    a_windows const here({pki().root});
    identity const  direct = made("localhost", &pki().root, kind::server, -day, day);
    auto            server = a_server(direct, {});
    server.trust_system();
    auto      client = qb::io::ssl::Context::adopt(SSL_CTX_new(TLS_client_method()));
    handshake one(client.native(), server.native());
    EXPECT_TRUE(one.run().completed);
    EXPECT_EQ(sk_X509_num(SSL_get_peer_cert_chain(one.client.get())), 1);
    EXPECT_EQ(windows.searched + windows.asked, 0);
}

// =============================================================================
// WHAT FAILS, AND WHAT IS LEFT BEHIND
// =============================================================================

/**
 * @test Whichever call of Windows fails, nothing is added: the peer is refused as if Windows were not there, and what was
 *       handed out is given back. The next verification asks again.
 */
TEST(SslWindowsTrust, AFailureOfWindowsAddsNothing) {
    a_windows const here({pki().root});
    for (auto const which : {call::find_name, call::open_memory, call::add, call::chain, call::policy, call::find_root})
        for (bool const of_a_client : {false, true}) {
            SCOPED_TRACE("call " + std::to_string(static_cast<int>(which)) + (of_a_client ? ", of a client" : ", of a server"));
            windows.failing = which;
            EXPECT_EQ(of_a_client ? server_verifies(pki().client, {pki().issuer}) : client_verifies(pki().server, {pki().issuer}),
                      nobody_trusts_it);
            EXPECT_EQ(windows.held, 0);
            windows.failing = call::none;
            EXPECT_EQ(of_a_client ? server_verifies(pki().client, {pki().issuer}) : client_verifies(pki().server, {pki().issuer}), accepted);
        }
}

/**
 * @test Windows refuses by the status of the chain it built or by its policy for TLS: either is enough, the other content.
 *       A root that Windows trusts by a signed list, and so through a second chain, is not given
 */
TEST(SslWindowsTrust, EitherAnswerOfWindowsRefuses) {
    a_windows const here({pki().root});
    for (auto const which : {call::status_refuses, call::policy_refuses, call::root_by_a_list})
        for (bool const of_a_client : {false, true}) {
            SCOPED_TRACE(std::string(which == call::status_refuses   ? "the status"
                                     : which == call::policy_refuses ? "the policy"
                                                                     : "a list")
                         + (of_a_client ? ", of a client" : ", of a server"));
            windows.failing = which;
            EXPECT_EQ(of_a_client ? server_verifies(pki().client, {pki().issuer}) : client_verifies(pki().server, {pki().issuer}),
                      nobody_trusts_it);
        }
    EXPECT_EQ(windows.asked, 6);
    windows.failing = call::none;
}

/**
 * @test The thread's OpenSSL queue and its last error are the program's after a verification, trusted, refused or failed
 */
TEST(SslWindowsTrust, NothingIsLeftInTheThread) {
    a_windows const here({pki().root});
    // The search alone, on a store with no location of OpenSSL's: a lookup in a directory leaves an error of its own.
    auto const        filled = qb::io::ssl::Context::client();
    auto const        client = qb::io::ssl::Context::adopt(SSL_CTX_new(TLS_client_method()));
    X509_STORE *const from = SSL_CTX_get_cert_store(filled.native()), *const to = SSL_CTX_get_cert_store(client.native());
    X509_STORE_set_get_issuer(to, X509_STORE_get_get_issuer(from));
    X509_STORE_set_cleanup(to, X509_STORE_get_cleanup(from));
    for (auto const which : {call::none, call::find_name, call::open_memory, call::add, call::chain, call::policy, call::find_root}) {
        SCOPED_TRACE("call " + std::to_string(static_cast<int>(which)));
        verification const one(client.native(), pki().server, {pki().issuer});
        windows.failing = which;
        ERR_clear_error();
        ERR_raise(ERR_LIB_USER, 41);
        ERR_set_mark();
        ERR_raise(ERR_LIB_USER, 42);
        ::SetLastError(1234);
        int const   code = one.run();
        DWORD const last = ::GetLastError();
        EXPECT_EQ(code, which == call::none ? X509_V_OK : X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY);
        EXPECT_EQ(last, 1234u);
        EXPECT_EQ(ERR_GET_REASON(ERR_peek_last_error()), 42);
        EXPECT_EQ(ERR_pop_to_mark(), 1);
        EXPECT_EQ(ERR_GET_REASON(ERR_get_error()), 41);
        EXPECT_EQ(ERR_get_error(), 0u);
    }
}

/// The errors of the thread's queue, oldest first; the queue is emptied.
std::vector<unsigned long>
queued() {
    std::vector<unsigned long> all;
    while (unsigned long const one = ERR_get_error())
        all.push_back(one);
    return all;
}

/// A lookup that finds nothing and queues four errors a search, the first alone not the system's, as 3.0.2 does for default
/// locations that are not there. SSL_get_error() reads the oldest entry. OpenSSL's queue holds fifteen: its own three
/// searches and the refusal fit.
void
queueing_lookup(X509_STORE *store) {
    static X509_LOOKUP_METHOD *const method = [] {
        X509_LOOKUP_METHOD *const made = X509_LOOKUP_meth_new("queues");
        X509_LOOKUP_meth_set_get_by_subject(made, [](X509_LOOKUP *, X509_LOOKUP_TYPE, auto *, X509_OBJECT *) {
            ERR_raise(ERR_LIB_USER, 1);
            for (int i = 0; i < 3; ++i)
                ERR_raise(ERR_LIB_SYS, ERROR_FILE_NOT_FOUND);
            return 0;
        });
        return made;
    }();
    X509_STORE_add_lookup(store, method);
}

/**
 * @test A refused handshake leaves the queue it left before, and SSL_get_error() says the same as with OpenSSL's default
 *       locations alone, whatever a search queues
 */
TEST(SslWindowsTrust, ARefusalIsToldAsBefore) {
    a_windows const here({pki().root}, limits()[5].set); // disallowed
    auto const      server = a_server(pki().server, {pki().issuer});
    struct told {
        int                        error;
        std::vector<unsigned long> queue;
    };
    auto const refusal = [&](SSL_CTX *client) {
        handshake one(client, server.native());
        ERR_clear_error();
        int answer = SSL_do_handshake(one.client.get());
        for (int i = 0; i < 16 && SSL_get_error(one.client.get(), answer) == SSL_ERROR_WANT_READ; ++i) {
            SSL_do_handshake(one.server.get());
            ERR_clear_error();
            answer = SSL_do_handshake(one.client.get());
        }
        return told{SSL_get_error(one.client.get(), answer), queued()};
    };
    for (bool const queues : {false, true}) {
        SCOPED_TRACE(queues ? "each search queues errors" : "the default locations alone");
        windows.asked     = 0;
        auto const client = qb::io::ssl::Context::client();
        if (queues)
            queueing_lookup(SSL_CTX_get_cert_store(client.native()));
        auto const with = refusal(client.native());
        EXPECT_EQ(windows.asked, 1);
        auto const bare = qb::io::ssl::Context::adopt(SSL_CTX_new(TLS_client_method()));
        SSL_CTX_set_default_verify_paths(bare.native());
        SSL_CTX_set_verify(bare.native(), SSL_VERIFY_PEER, nullptr);
        if (queues)
            queueing_lookup(SSL_CTX_get_cert_store(bare.native()));
        auto const without = refusal(bare.native());
        EXPECT_EQ(windows.asked, 1);
        EXPECT_EQ(with.error, without.error);
        EXPECT_EQ(with.queue, without.queue);
        ASSERT_FALSE(with.queue.empty());
        EXPECT_EQ(ERR_GET_REASON(with.queue.back()), SSL_R_CERTIFICATE_VERIFY_FAILED);
        if (queues)
            EXPECT_GE(without.queue.size(), 13u) << "what the searches queue is not seen";
    }
}

/**
 * @test Windows judges at the date the program verifies at; one it cannot be told adds nothing
 */
TEST(SslWindowsTrust, WindowsJudgesAtTheProgramsDate) {
    a_windows const   here({pki().root});
    std::time_t const now    = std::time(nullptr);
    auto const        client = qb::io::ssl::Context::client();
    auto const        at     = [&](std::time_t when) {
        verification const one(client.native(), pki().server, {pki().issuer});
        X509_VERIFY_PARAM_set_time(X509_STORE_CTX_get0_param(one.check.get()), when);
        return one.run();
    };
    EXPECT_EQ(at(now + 30 * day), X509_V_OK);
    EXPECT_TRUE(windows.dated);
    ULARGE_INTEGER told;
    told.LowPart  = windows.date.dwLowDateTime;
    told.HighPart = windows.date.dwHighDateTime;
    EXPECT_EQ(static_cast<long long>(told.QuadPart / 10000000u) - 11644473600, static_cast<long long>(now) + 30 * day);
    EXPECT_EQ(at(now + 300 * day), X509_V_ERR_CERT_HAS_EXPIRED);
    // A program that reads no date has a peer whose own certificate is expired: it said so. An issuer's is Windows' to refuse.
    auto const undated = [&](identity const &peer, identity const &issuer) {
        verification const one(client.native(), peer, {issuer});
        X509_VERIFY_PARAM_set_flags(X509_STORE_CTX_get0_param(one.check.get()), X509_V_FLAG_NO_CHECK_TIME);
        return one.run();
    };
    identity const old = made("an old issuer", &pki().root, kind::authority, -100 * day, -day);
    EXPECT_EQ(undated(made("localhost", &pki().issuer, kind::server, -100 * day, -day), pki().issuer), X509_V_OK);
    EXPECT_EQ(undated(made("localhost", &old, kind::server, -day, day), old), X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY);
    windows.asked = 0;
    for (std::time_t const outside : {std::time_t{-11644473601}, std::time_t{253402300800}})
        EXPECT_NE(at(outside), X509_V_OK);
    EXPECT_EQ(windows.asked, 0);
    verification const today(client.native(), pki().server, {pki().issuer});
    EXPECT_EQ(today.run(), X509_V_OK);
    EXPECT_FALSE(windows.dated);
}

/**
 * @test At a date the program chose, an issuer or a root that is out of date then brings no authority, though it is good
 *       today and Windows says nothing of it: not even through another certificate of the same issuer, good at that date,
 *       which Windows refuses, whoever holds each. One that Windows accepts brings it. In both roles, later and earlier than
 *       today, the date set on the context or on the connection, X509_V_FLAG_NO_CHECK_TIME beside it or not
 */
TEST(SslWindowsTrust, EveryCertificateIsJudgedAtTheProgramsDate) {
    struct {
        char const *name;
        long        from, to, when; // the dates of what is out of date at `when`
        ended       end;            // OpenSSL's, for it
    } const dates[] = {
        {"expired by then", -20 * day, 10 * day, 30 * day, expired},
        {"not valid yet then", -5 * day, 90 * day, -10 * day, {false, X509_V_ERR_CERT_NOT_YET_VALID}}
    };
    enum where { nowhere, on_the_context, on_the_connection, beside_no_check };
    for (auto const &date : dates)
        for (bool const of_a_client : {false, true})
            for (where const set : {on_the_context, on_the_connection, beside_no_check}) {
                SCOPED_TRACE(std::string(date.name) + (of_a_client ? ", a server verifies" : ", a client verifies")
                             + (set == on_the_context      ? ", on the context"
                                : set == on_the_connection ? ", on the connection"
                                                           : ", with NO_CHECK_TIME"));
                auto const verified = [&](identity const &issuer, std::vector<identity> const &sent, where chosen) {
                    identity const peer = made("localhost", &issuer, of_a_client ? kind::client : kind::server, -50 * day, 50 * day);
                    auto client = of_a_client ? qb::io::ssl::Context::adopt(SSL_CTX_new(TLS_client_method())) : qb::io::ssl::Context::client();
                    auto server = of_a_client ? a_server(pki().server, {pki().issuer}) : a_server(peer, sent);
                    if (of_a_client) {
                        show(client.native(), peer, sent);
                        server.trust_system().verify(qb::io::ssl::VerifyMode::peer_require);
                    }
                    std::time_t const then = std::time(nullptr) + date.when;
                    if (chosen == on_the_context)
                        X509_VERIFY_PARAM_set_time(SSL_CTX_get0_param(of_a_client ? server.native() : client.native()), then);
                    handshake   one(client.native(), server.native());
                    auto *const param = SSL_get0_param(of_a_client ? one.server.get() : one.client.get());
                    if (chosen == on_the_connection || chosen == beside_no_check)
                        X509_VERIFY_PARAM_set_time(param, then);
                    if (chosen == beside_no_check)
                        X509_VERIFY_PARAM_set_flags(param, X509_V_FLAG_NO_CHECK_TIME);
                    auto const end = one.run(of_a_client);
                    ERR_clear_error();
                    return end;
                };
                identity const brief   = made("an issuer", &pki().root, kind::authority, date.from, date.to);
                identity const refused = made("an issuer", &pki().root, kind::authority, -60 * day, 90 * day, &brief, {code_signing_alone()});
                identity const lasting = made("an issuer", &pki().root, kind::authority, -60 * day, 90 * day, &brief);
                {
                    a_windows const here({pki().root});
                    EXPECT_EQ(verified(pki().issuer, {pki().issuer}, set), accepted);
                    EXPECT_EQ(verified(brief, {brief}, nowhere), accepted) << "today";
                    EXPECT_EQ(verified(brief, {brief}, set), nobody_trusts_it);
                    EXPECT_EQ(verified(brief, {brief, refused}, set), nobody_trusts_it);
                    EXPECT_EQ(verified(brief, {refused, brief}, set), nobody_trusts_it);
                    EXPECT_EQ(verified(brief, {brief, lasting}, set), accepted) << "beside one that lasts";
                    EXPECT_EQ(verified(brief, {lasting, brief}, set), accepted) << "beside one that lasts, sent first";
                }
                {
                    a_windows const here({pki().root}, {}, {brief});
                    EXPECT_EQ(verified(brief, {refused}, set), nobody_trusts_it) << "Windows holds the one out of date";
                    EXPECT_EQ(verified(brief, {lasting}, set), accepted) << "Windows holds the one out of date";
                }
                {
                    a_windows const here({pki().root}, {}, {lasting});
                    EXPECT_EQ(verified(brief, {brief}, set), date.end) << "Windows holds the one that lasts";
                }
                identity const  root  = made("a root", nullptr, kind::authority, date.from, date.to);
                identity const  under = made("an issuer", &root, kind::authority, -60 * day, 90 * day);
                a_windows const here({root});
                EXPECT_EQ(verified(under, {under}, nowhere), accepted) << "today";
                EXPECT_EQ(verified(under, {under}, set), nobody_trusts_it);
            }
}

/**
 * @test The first and the last second of an issuer and of a root: where OpenSSL alone takes the chain of an authority the
 *       program named, the one of Windows' is taken; where it finds a date wrong, no authority is given. The second a
 *       certificate ends at is one of those: Windows still takes it, OpenSSL does not. The peer's own dates are OpenSSL's
 */
TEST(SslWindowsTrust, TheFirstAndTheLastSecondAreThoseOfOpenSsl) {
    auto const second_of = [](ASN1_TIME const *time) {
        std::tm parts{};
        EXPECT_EQ(ASN1_TIME_to_tm(time, &parts), 1);
        return ::_mkgmtime(&parts);
    };
    enum element { of_the_peer, of_the_issuer, of_the_root };
    auto const client = qb::io::ssl::Context::client();
    for (element const edge : {of_the_peer, of_the_issuer, of_the_root}) {
        auto const from = [&](element one) {
            return one == edge ? -20 * day : -60 * day;
        };
        auto const to = [&](element one) {
            return one == edge ? 10 * day : 90 * day;
        };
        identity const root    = made("a root", nullptr, kind::authority, from(of_the_root), to(of_the_root));
        identity const issuer  = made("an issuer", &root, kind::authority, from(of_the_issuer), to(of_the_issuer));
        identity const refused = made("an issuer", &root, kind::authority, -60 * day, 90 * day, &issuer, {code_signing_alone()});
        identity const peer    = made("localhost", &issuer, kind::server, from(of_the_peer), to(of_the_peer));
        auto const     own     = qb::io::ssl::Context::adopt(SSL_CTX_new(TLS_client_method()));
        X509_STORE_add_cert(SSL_CTX_get_cert_store(own.native()), root.x509.get());
        a_windows const   here({root});
        X509 *const       which = (edge == of_the_peer ? peer : edge == of_the_issuer ? issuer : root).x509.get();
        std::time_t const first = second_of(X509_get0_notBefore(which)), last = second_of(X509_get0_notAfter(which));
        auto const        at = [&](qb::io::ssl::Context const &context, std::vector<identity> const &sent, std::time_t when) {
            verification const one(context.native(), peer, sent);
            one.at(when);
            return one.run();
        };
        struct {
            std::time_t when;
            int         openssl;
        } const rows[] = {
            {first - 1, X509_V_ERR_CERT_NOT_YET_VALID},
            {first, X509_V_OK},
            {first + 1, X509_V_OK},
            {last - 1, X509_V_OK},
            {last, X509_V_ERR_CERT_HAS_EXPIRED},
            {last + 1, X509_V_ERR_CERT_HAS_EXPIRED}
        };
        for (auto const &row : rows) {
            SCOPED_TRACE((edge == of_the_peer     ? "the peer, first second "
                          : edge == of_the_issuer ? "the issuer, first second "
                                                  : "the root, first second ")
                         + std::to_string(row.when - first) + ", last second " + std::to_string(row.when - last));
            EXPECT_EQ(at(own, {issuer}, row.when), row.openssl);
            int const expected = row.openssl == X509_V_OK || edge == of_the_peer ? row.openssl : X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY;
            EXPECT_EQ(at(client, {issuer}, row.when), expected);
            EXPECT_EQ(at(client, {issuer, refused}, row.when), expected);
        }
    }
}

/**
 * @test Nothing is fetched: a chain that names a place for its issuer and for its revocation list, and that Windows cannot
 *       complete, connects to neither
 */
TEST(SslWindowsTrust, NothingIsFetched) {
    WSADATA started;
    ASSERT_EQ(::WSAStartup(MAKEWORD(2, 2), &started), 0);
    SOCKET const listening = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in  address{};
    address.sin_family           = AF_INET;
    address.sin_addr.S_un.S_addr = ::htonl(INADDR_LOOPBACK);
    int size                     = sizeof(address);
    ASSERT_EQ(::bind(listening, reinterpret_cast<sockaddr *>(&address), size), 0);
    ASSERT_EQ(::listen(listening, 8), 0);
    ASSERT_EQ(::getsockname(listening, reinterpret_cast<sockaddr *>(&address), &size), 0);
    u_long without_waiting = 1;
    ::ioctlsocket(listening, FIONBIO, &without_waiting);
    std::string const                              place = "URI:http://127.0.0.1:" + std::to_string(::ntohs(address.sin_port));
    std::vector<std::pair<int, std::string>> const named{
        {NID_info_access, "caIssuers;" + place + "/issuer.cer"}, {NID_crl_distribution_points, place + "/revoked.crl"}
    };
    identity const issuer = made("qb issuer", &pki().root, kind::authority, -day, day, nullptr, named);
    identity const leaf   = made("localhost", &issuer, kind::server, -day, day, nullptr, named);
    {
        a_windows const here({pki().root});
        EXPECT_EQ(client_verifies(leaf, {issuer}), accepted) << "the revocation list is not asked for";
        EXPECT_EQ(client_verifies(leaf, {}), nobody_trusts_it) << "the issuer is not asked for";
    }
    {
        a_windows const here({made("qb root", nullptr, kind::authority, -day, day)}); // of that name, and not that key
        EXPECT_EQ(client_verifies(leaf, {issuer}), nobody_trusts_it);
        EXPECT_EQ(windows.asked, 1);
    }
    EXPECT_EQ(::accept(listening, nullptr, nullptr), INVALID_SOCKET) << "something was fetched";
    EXPECT_EQ(::WSAGetLastError(), WSAEWOULDBLOCK);
    ::closesocket(listening);
    ::WSACleanup();
}

/**
 * @test A session resumed verifies nothing again: Windows is not asked
 */
TEST(SslWindowsTrust, ASessionResumedAsksNothing) {
    a_windows const here({pki().root});
    auto            client = qb::io::ssl::Context::client();
    auto const      server = a_server(pki().server, {pki().issuer});
    client.max_version(qb::io::ssl::TlsVersion::v1_2); // where the session is there once the handshake ends
    handshake first(client.native(), server.native());
    ASSERT_EQ(first.run(), accepted);
    std::unique_ptr<SSL_SESSION, decltype(&SSL_SESSION_free)> const session{SSL_get1_session(first.client.get()), &SSL_SESSION_free};
    int const                                                       searched = windows.searched;
    EXPECT_EQ(windows.asked, 1);
    handshake again(client.native(), server.native());
    SSL_set_session(again.client.get(), session.get());
    EXPECT_EQ(again.run(), accepted);
    EXPECT_EQ(SSL_session_reused(again.client.get()), 1);
    EXPECT_EQ(windows.asked, 1);
    EXPECT_EQ(windows.searched, searched);
}

/**
 * @test However many certificates a peer sends, Windows is asked once
 */
TEST(SslWindowsTrust, WindowsIsAskedOnceWhateverThePeerSends) {
    a_windows const       here({pki().root});
    std::vector<identity> sent{pki().issuer};
    for (int i = 0; i < 60; ++i)
        sent.push_back(made("qb root", i % 2 ? &pki().issuer : nullptr, kind::authority, -day, day));
    auto const client = qb::io::ssl::Context::client();
    EXPECT_EQ(verification(client.native(), pki().server, sent).run(), X509_V_OK);
    EXPECT_EQ(windows.asked, 1);
}

/**
 * @test A peer that sent more certificates than its connection takes is not shown to Windows, and is refused as before; one
 *       that sent exactly that is. The bound is moved once the certificates are in: a handshake lets no more through
 */
TEST(SslWindowsTrust, MoreThanAConnectionTakesIsNotShownToWindows) {
    static long below    = 0; // how far under the octets the peer sent the connection's bound is put
    static int  searches = 0; // what the program's own store was asked
    auto const  verify   = [](X509_STORE_CTX *ctx, void *) {
        long        octets = 0;
        auto *const sent   = X509_STORE_CTX_get0_untrusted(ctx);
        for (int i = 0; i < sk_X509_num(sent); ++i)
            octets += i2d_X509(sk_X509_value(sent, i), nullptr);
        SSL_set_max_cert_list(static_cast<SSL *>(X509_STORE_CTX_get_ex_data(ctx, SSL_get_ex_data_X509_STORE_CTX_idx())), octets - below);
        int const verdict = X509_verify_cert(ctx);
        searches          = counting_lookup(nullptr);
        return verdict;
    };
    for (bool const of_a_client : {false, true}) {
        a_windows const here({pki().root});
        SCOPED_TRACE(of_a_client ? "a server verifies" : "a client verifies");
        auto client = of_a_client ? qb::io::ssl::Context::adopt(SSL_CTX_new(TLS_client_method())) : qb::io::ssl::Context::client();
        auto server = a_server(pki().server, {pki().issuer});
        if (of_a_client) {
            show(client.native(), pki().client, {pki().issuer});
            server.trust_system().verify(qb::io::ssl::VerifyMode::peer_require);
        }
        SSL_CTX *const verifier = of_a_client ? server.native() : client.native();
        SSL_CTX_set_cert_verify_callback(verifier, verify, nullptr);
        counting_lookup(SSL_CTX_get_cert_store(verifier));
        auto const verdict = [&] {
            return handshake(client.native(), server.native()).run(of_a_client);
        };

        below = 1;
        EXPECT_EQ(verdict(), nobody_trusts_it);
        EXPECT_EQ(windows.opened + windows.searched + windows.asked, 0);
        int const refused = searches;
        X509_STORE_set_get_issuer(SSL_CTX_get_cert_store(verifier), nullptr); // OpenSSL alone
        EXPECT_EQ(verdict(), nobody_trusts_it);
        EXPECT_EQ(refused, searches) << "a search more than OpenSSL's own";
        ERR_clear_error();
    }
    below = 0;
    a_windows const here({pki().root});
    auto            client = qb::io::ssl::Context::client();
    auto const      server = a_server(pki().server, {pki().issuer});
    SSL_CTX_set_cert_verify_callback(client.native(), verify, nullptr);
    EXPECT_EQ(handshake(client.native(), server.native()).run(), accepted);
    EXPECT_EQ(windows.asked, 1);
}

// =============================================================================
// HANDLES, THREADS, THE STORE'S OPENING
// =============================================================================

/**
 * @test A thousand handshakes, accepted and refused, in both roles, give back every store, certificate and chain Windows
 *       handed out, and every block OpenSSL allocated
 */
TEST(SslWindowsTrust, AThousandHandshakesGiveEverythingBack) {
    ASSERT_EQ(allocator_taken, 1);
    a_windows const here({pki().root});
    identity const  expired     = made("localhost", &pki().issuer, kind::server, -100 * day, -day);
    identity const  unknown     = made("localhost", nullptr, kind::server, -day, day);
    auto const      one_of_each = [&] {
        EXPECT_EQ(client_verifies(pki().server, {pki().issuer}), accepted);
        EXPECT_EQ(client_verifies(pki().server, {pki().issuer, pki().root}), accepted);
        EXPECT_EQ(server_verifies(pki().client, {pki().issuer}), accepted);
        {
            auto const                                        client = qb::io::ssl::Context::client();
            std::unique_ptr<X509, decltype(&X509_free)> const own{X509_dup(pki().root.x509.get()), &X509_free}; // the program's
            X509_STORE_add_cert(SSL_CTX_get_cert_store(client.native()), own.get());
            EXPECT_EQ(handshake(client.native(), a_server(pki().server, {pki().issuer}).native()).run(), accepted);
        }
        EXPECT_FALSE(client_verifies(pki().server, {pki().issuer}, "elsewhere.example").completed);
        EXPECT_FALSE(client_verifies(expired, {pki().issuer}).completed);
        EXPECT_FALSE(client_verifies(unknown, {}).completed);
        EXPECT_FALSE(server_verifies(pki().client, {}).completed);
        for (auto const which : {call::add, call::chain, call::find_root}) {
            windows.failing = which;
            EXPECT_FALSE(client_verifies(pki().server, {pki().issuer}).completed);
        }
        windows.failing = call::none;
    };
    one_of_each();
    one_of_each();
    long const before = live;
    for (int i = 0; i < 100; ++i)
        one_of_each();
    EXPECT_EQ(windows.held, 0);
    EXPECT_LT(live - before, 50);
}

/// Ends such a process, and says what failed in it: GoogleTest prints nothing there, and shows what was written here.
[[noreturn]] void
end_of_the_process() {
    auto const &result = *::testing::UnitTest::GetInstance()->current_test_info()->result();
    for (int i = 0; i < result.total_part_count(); ++i)
        if (auto const &part = result.GetTestPartResult(i); part.failed())
            std::fprintf(stderr, "%s(%d): %s\n", part.file_name(), part.line_number(), part.message());
    std::exit(result.Failed() ? 1 : 0);
}

/// `body` in a process of its own, for what a process does once.
#define IN_A_PROCESS_OF_ITS_OWN(body)               \
    GTEST_FLAG_SET(death_test_style, "threadsafe"); \
    EXPECT_EXIT(                                    \
        {                                           \
            body();                                 \
            end_of_the_process();                   \
        },                                          \
        ::testing::ExitedWithCode(0), "")

/// An authority that comes and goes, in ROOT or in the store of the program's, and what one X509_STORE_CTX answers then.
class an_authority_that_comes_and_goes {
public:
    /// The order OpenSSL searches in: the authorities it trusts before the certificates sent, or after them; then with a
    /// second look lower in the chain, or none.
    enum class order { trusted_first, sent_first, sent_first_alone };
    using step = std::function<void(verification const &)>;

    an_authority_that_comes_and_goes()
        : _with(windows.root, windows.engine) {
        CERT_CHAIN_ENGINE_CONFIG config{};
        config.cbSize         = sizeof(config);
        config.hExclusiveRoot = _without.first = ::CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, nullptr);
        EXPECT_TRUE(::CertCreateCertificateChainEngine(&config, &_without.second));
        for (auto const *const one : {&_root, &_unknown, &_crossed, &_upper, &_lower, &_peer})
            EXPECT_EQ(X509_check_purpose(one->x509.get(), -1, 0), 1); // read now: one read without memory stays invalid
    }
    an_authority_that_comes_and_goes(an_authority_that_comes_and_goes const &)            = delete;
    an_authority_that_comes_and_goes &operator=(an_authority_that_comes_and_goes const &) = delete;
    ~an_authority_that_comes_and_goes() {
        std::tie(windows.root, windows.engine) = _with;
        ::CertFreeCertificateChainEngine(_without.second);
        ::CertCloseStore(_without.first, 0);
    }

    /// Verifies as `first` does, removes or adds the authority, does what `between` does, and verifies again with the same
    /// X509_STORE_CTX. Each way: the peer's issuer at the top of what was sent, or a certificate nobody trusts above it,
    /// when OpenSSL finds the authority lower in the chain. `memory`: the first with each of its allocations refused in
    /// turn, for OpenSSL's usual order and for the one that goes down the chain.
    void
    each_way(step const &first, step const &between, bool memory = false) {
        for (order const searches : {order::trusted_first, order::sent_first, order::sent_first_alone})
            for (bool const crossed : {false, true})
                for (bool const the_programs : {false, true})
                    for (bool const added : {false, true}) {
                        if (crossed && searches == order::sent_first_alone)
                            continue; // refused, whoever is trusted
                        if (memory && (searches == order::sent_first_alone || crossed != (searches == order::sent_first)))
                            continue; // the two that differ: up the chain, or down it
                        SCOPED_TRACE(std::string(the_programs ? "the program's authority" : "ROOT's authority")
                                     + (added ? " added" : " removed") + (crossed ? ", a certificate nobody trusts sent above" : "")
                                     + (searches == order::trusted_first ? "" : ", the certificates sent looked at first")
                                     + (searches == order::sent_first_alone ? ", one look" : ""));
                        bool last = false;
                        for (long refused = memory ? 1 : 0; !last && !::testing::Test::HasFailure(); ++refused) {
                            SCOPED_TRACE("allocation " + std::to_string(refused));
                            verification const one(_client.native(), _peer,
                                                   crossed ? std::vector{_lower, _upper, _crossed} : std::vector{_lower, _upper});
                            auto *const        param = X509_STORE_CTX_get0_param(one.check.get());
                            int const          depth = X509_VERIFY_PARAM_get_depth(param);
                            if (searches != order::trusted_first)
                                X509_VERIFY_PARAM_clear_flags(param, X509_V_FLAG_TRUSTED_FIRST);
                            if (searches == order::sent_first_alone)
                                X509_VERIFY_PARAM_set_flags(param, X509_V_FLAG_NO_ALT_CHAINS);
                            trusted(!added, the_programs);
                            until_refused = refused;
                            first(one);
                            last = until_refused.exchange(0) > 0 || refused == 0; // fewer were made: nothing was refused
                            trusted(added, the_programs);
                            X509_VERIFY_PARAM_set_depth(param, depth);
                            X509_STORE_CTX_set0_verified_chain(one.check.get(), nullptr);
                            X509_STORE_CTX_set_error(one.check.get(), X509_V_OK);
                            between(one);
                            EXPECT_EQ(one.run() == X509_V_OK, added) << "code " << X509_STORE_CTX_get_error(one.check.get());
                            ERR_clear_error();
                        }
                    }
    }

private:
    void
    trusted(bool yes, bool by_the_program) {
        std::tie(windows.root, windows.engine) = yes && !by_the_program ? _with : _without;
        auto *const own                        = X509_STORE_get0_objects(SSL_CTX_get_cert_store(_client.native()));
        while (sk_X509_OBJECT_num(own) > 0)
            X509_OBJECT_free(sk_X509_OBJECT_pop(own));
        if (yes && by_the_program)
            X509_STORE_add_cert(SSL_CTX_get_cert_store(_client.native()), _root.x509.get());
    }

    identity const                          _root    = made("an authority", nullptr, kind::authority, -90 * day, 90 * day);
    identity const                          _unknown = made("an unknown authority", nullptr, kind::authority, -90 * day, 90 * day);
    identity const                          _crossed = made("an authority", &_unknown, kind::authority, -90 * day, 90 * day, &_root);
    identity const                          _upper   = made("its first issuer", &_root, kind::authority, -90 * day, 90 * day);
    identity const                          _lower   = made("its second issuer", &_upper, kind::authority, -90 * day, 90 * day);
    identity const                          _peer    = made("localhost", &_lower, kind::server, -day, day);
    a_windows const                         _here{{_root}};
    qb::io::ssl::Context const              _client = qb::io::ssl::Context::client();
    std::pair<HCERTSTORE, HCERTCHAINENGINE> _with, _without;
};

/**
 * @test One X509_STORE_CTX verifies twice, and the authority of the peer is removed or added in between, in ROOT or in the
 *       program's store: the second answer is of what is trusted then. However the first ended, at a depth the program set
 *       too, and whatever the program does to the context between the two
 */
TEST(SslWindowsTrust, AnAuthorityRemovedOrAddedBetweenTwoVerificationsIsSeen) {
    an_authority_that_comes_and_goes authority;
    for (int const depth : {100, 0, 1, 2}) {
        SCOPED_TRACE("the first at a depth of " + std::to_string(depth));
        auto const first = [&](verification const &one) {
            X509_VERIFY_PARAM_set_depth(X509_STORE_CTX_get0_param(one.check.get()), depth);
            one.run();
        };
        authority.each_way(first, [](verification const &) {});
        authority.each_way(first, [](verification const &one) { X509_STORE_CTX_set_current_cert(one.check.get(), nullptr); });
        authority.each_way(first, [](verification const &one) { X509_STORE_CTX_set_error_depth(one.check.get(), 7); });
        authority.each_way(first, [](verification const &one) { // the other order, and the second look given back
            auto *const param         = X509_STORE_CTX_get0_param(one.check.get());
            bool const  trusted_first = (X509_VERIFY_PARAM_get_flags(param) & X509_V_FLAG_TRUSTED_FIRST) != 0;
            X509_VERIFY_PARAM_clear_flags(param, X509_V_FLAG_TRUSTED_FIRST | X509_V_FLAG_NO_ALT_CHAINS);
            if (!trusted_first)
                X509_VERIFY_PARAM_set_flags(param, X509_V_FLAG_TRUSTED_FIRST);
        });
    }
}

/**
 * @test The same, when OpenSSL lacked memory in the first verification: each of its allocations is refused in turn
 */
TEST(SslWindowsTrust, AnAuthorityRemovedOrAddedAfterAVerificationThatLackedMemoryIsSeen) {
    auto const swept = [] {
        an_authority_that_comes_and_goes().each_way([](verification const &one) { one.run(); }, [](verification const &) {}, true);
    };
    IN_A_PROCESS_OF_ITS_OWN(swept);
}

/**
 * @test The certificates sent are looked at first, and the way down their chain ends at an issuer the program holds, that
 *       leads nowhere: Windows is asked once, and the next verification is a new one all the same
 */
TEST(SslWindowsTrust, AWayDownThatEndsAtAnIssuerOfTheProgramsEndsTheVerification) {
    identity const root = made("an authority", nullptr, kind::authority, -day, day);
    identity const sent = made("an issuer", &root, kind::authority, -day, day);
    identity const lost = made("nobody's authority", nullptr, kind::authority, -day, day);
    identity const its  = made("an issuer", &lost, kind::authority, -day, day, &sent);
    identity const peer = made("localhost", &sent, kind::server, -day, day);
    for (bool const verified_by_the_program : {false, true}) {
        auto const client = qb::io::ssl::Context::client();
        X509_STORE_add_cert(SSL_CTX_get_cert_store(client.native()), its.x509.get());
        verification const one(client.native(), peer, {sent});
        X509_VERIFY_PARAM_clear_flags(X509_STORE_CTX_get0_param(one.check.get()), X509_V_FLAG_TRUSTED_FIRST);
        if (verified_by_the_program)
            X509_STORE_CTX_set_verify(one.check.get(), names_no_certificate);
        {
            a_windows const without({});
            EXPECT_NE(one.run(), X509_V_OK);
        }
        X509_STORE_CTX_set0_verified_chain(one.check.get(), nullptr);
        X509_STORE_CTX_set_error(one.check.get(), X509_V_OK);
        a_windows const here({root});
        EXPECT_EQ(one.run(), X509_V_OK);
        EXPECT_EQ(windows.asked, 1);
        ERR_clear_error();
    }
}

/**
 * @test A peer whose certificate signed itself, as OpenSSL reads it, and that sends others of its name, any of which could
 *       have issued it: Windows is shown that one alone, each of the two times OpenSSL searches. What is accepted is what was
 *       when all were shown: the peer ROOT holds itself, never one by the name of a root, with its key or signed by it
 */
TEST(SslWindowsTrust, APeerThatSignedItselfIsShownToWindowsAlone) {
    identity const        root    = made("a root", nullptr, kind::authority, -day, day);
    identity const        itself  = made("a root", nullptr, kind::server, -day, day);
    identity const        its_key = made("a root", nullptr, kind::server, -day, day, &root);
    identity const        by_root = made("a root", &root, kind::server, -day, day);
    std::vector<identity> many{root};
    for (int i = 0; i < 11; ++i)
        many.push_back(made("a root", nullptr, kind::authority, -day, day));
    for (auto const &[what, peer, alone] :
         {std::tuple{"its own key", &itself, true}, std::tuple{"the key of the root", &its_key, true},
          std::tuple{"its own key, signed by the root", &by_root, false}})
        for (bool const held : {false, true})
            for (bool const others : {false, true})
                for (bool const of_a_client : {false, true}) {
                    SCOPED_TRACE(std::string(what) + (held ? ", held by ROOT" : ", ROOT holds the root")
                                 + (others ? ", twelve sent" : ", sent alone") + (of_a_client ? ", a client" : ", a server"));
                    identity const     one = of_a_client ? made("a root", alone ? nullptr : &root, kind::client, -day, day, peer) : *peer;
                    a_windows const    here({held ? one : root});
                    auto const         client = qb::io::ssl::Context::client();
                    verification const check(client.native(), one, others ? many : std::vector<identity>{});
                    if (of_a_client)
                        check.of_a_client();
                    windows.shown       = 0;
                    bool const accepted = check.run() == X509_V_OK;
                    ERR_clear_error();
                    EXPECT_EQ(accepted, held && alone);
                    EXPECT_EQ(windows.asked, accepted ? 1 : 2);
                    EXPECT_EQ(windows.shown, windows.asked);
                }
}

/**
 * @test Once the statics of this code are gone, OpenSSL calls nothing of it: an X509_STORE_CTX that outlives them is freed
 *       without what it kept, where one freed before takes it along. A library that goes leaves no address behind
 */
TEST(SslWindowsTrust, WhatIsKeptIsNotOpenSslsToFreeOnceThisCodeIsGone) {
    auto const outlived = [] {
        static a_windows const               here({pki().root});
        static auto const                    client = qb::io::ssl::Context::client();
        static std::unique_ptr<verification> left;
        static long                          usual = 0;
        std::atexit([] { // it runs after the end of the statics made from here: those of the first verification
            long const held = live;
            left->check.reset();
            long const freed = held - live;
            std::fprintf(stderr, "freed before %ld, after %ld\n", usual, freed);
            std::_Exit(freed > 0 && freed < usual ? 0 : 1);
        });
        auto const verified = [] {
            auto made = std::make_unique<verification>(client.native(), pki().server, std::vector{pki().issuer});
            EXPECT_EQ(made->run(), X509_V_OK);
            return made;
        };
        for (int i = 0; i < 3; ++i) {
            auto const one  = verified();
            long const held = live;
            one->check.reset();
            usual = held - live;
        }
        left = verified();
        if (::testing::Test::HasFailure())
            std::_Exit(2);
    };
    IN_A_PROCESS_OF_ITS_OWN(outlived);
}

/**
 * @test OpenSSL has no memory for the place a verification keeps its answer in, at the first of a process: that peer is
 *       refused, and the next is accepted
 */
TEST(SslWindowsTrust, APlaceThatCouldNotBeMadeIsMadeByTheNextVerification) {
    auto const missed = [] {
        a_windows const    here({pki().root});
        auto const         client = qb::io::ssl::Context::client();
        verification const first(client.native(), pki().server, {pki().issuer});
        refused_of_a_place = 0;
        EXPECT_EQ(first.run(), X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY);
        EXPECT_GT(refused_of_a_place.exchange(-1), 0) << "nothing was refused: OpenSSL does not name its files";
        EXPECT_EQ(verification(client.native(), pki().server, {pki().issuer}).run(), X509_V_OK);
    };
    IN_A_PROCESS_OF_ITS_OWN(missed);
}

/**
 * @test OpenSSL lacks memory from the first verification of a process on, one allocation later each time: as soon as there
 *       is enough, the peer is accepted. Then one allocation is refused, each in turn: the next verification is accepted
 */
TEST(SslWindowsTrust, MemoryThatLacksRefusesOneVerification) {
    auto const swept = [] {
        a_windows const here({pki().root});
        auto const      client   = qb::io::ssl::Context::client();
        auto const      verified = [&](long which, bool since) {
            verification const one(client.native(), pki().server, {pki().issuer});
            refused_since  = since;
            until_refused  = which;
            int const code = one.run();
            until_refused  = 0;
            ERR_clear_error();
            return code;
        };
        // A certificate whose extensions OpenSSL lacked memory to read stays invalid: these two serve every verification here,
        // where a connection has its own.
        for (auto const *const one : {&pki().server, &pki().issuer})
            ASSERT_EQ(X509_check_purpose(one->x509.get(), -1, 0), 1);
        long enough = 1;
        while (verified(enough, true) != X509_V_OK && enough < 5000)
            ++enough;
        EXPECT_GT(enough, 50);
        ASSERT_LT(enough, 5000) << "no peer is accepted in this process any more";
        for (long which = 1; which <= enough; ++which) {
            verified(which, false);
            ASSERT_EQ(verified(0, false), X509_V_OK) << "after allocation " << which;
        }
    };
    IN_A_PROCESS_OF_ITS_OWN(swept);
}

/**
 * @test OpenSSL lacks memory once, at each allocation of a verification in turn. One that ends so can end after Windows
 *       answered, and OpenSSL then names no certificate. The next with the same X509_STORE_CTX is for another certificate, or
 *       for others sent, in another role or at another date, which Windows refuses: it never has the first one's answer
 */
TEST(SslWindowsTrust, AVerificationThatLackedMemoryLeavesNoAnswerToAnother) {
    auto const swept = [] {
        identity const young   = made("localhost", &pki().issuer, kind::server, -day, day);
        identity const refused = made("qb issuer", &pki().root, kind::authority, -day, day, &pki().issuer, {code_signing_alone()});
        identity const brief   = made("an issuer", &pki().root, kind::authority, -day, 10 * day);
        identity const lasting = made("an issuer", &pki().root, kind::authority, -2 * day, 90 * day, &brief, {code_signing_alone()});
        identity const under   = made("localhost", &brief, kind::server, -day, 90 * day);
        for (auto const *const one : {&pki().server, &pki().client, &pki().issuer, &young, &refused, &brief, &lasting, &under})
            ASSERT_EQ(X509_check_purpose(one->x509.get(), -1, 0), 1); // read now: one read without memory stays invalid
        auto const client = qb::io::ssl::Context::client();
        auto const sweep  = [&](char const *what, identity const &peer, std::vector<identity> const &sent, bool of_a_client,
                                std::function<void(verification const &)> const &change) {
            SCOPED_TRACE(what);
            int answered = 0; // those that ended with Windows' answer and no certificate named
            for (long which = 1, left = 0; left == 0; ++which) {
                ASSERT_LT(which, 5000);
                verification const one(client.native(), peer, sent);
                if (of_a_client)
                    one.of_a_client();
                windows.asked  = 0;
                until_refused  = which;
                int const code = one.run();
                left           = until_refused.exchange(0); // some left: nothing was refused, the last turn
                if (code != X509_V_OK && windows.asked == 1 && X509_STORE_CTX_get_current_cert(one.check.get()) == nullptr)
                    ++answered;
                change(one);
                X509_STORE_CTX_set0_verified_chain(one.check.get(), nullptr);
                X509_STORE_CTX_set_error(one.check.get(), X509_V_OK);
                EXPECT_EQ(one.run(), X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY) << "after allocation " << which;
                ERR_clear_error();
            }
            EXPECT_GT(answered, 0);
        };
        {
            a_windows const here({pki().root}, dated(CERT_NOT_BEFORE_FILETIME_PROP_ID, -10 * day)); // no peer issued since then
            sweep("another certificate", pki().server, {pki().issuer}, false,
                  [&](verification const &one) { X509_STORE_CTX_set_cert(one.check.get(), young.x509.get()); });
        }
        {
            a_windows const here({pki().root});
            sweep("another certificate sent", pki().server, {pki().issuer}, false,
                  [&](verification const &one) { sk_X509_set(one.sent.get(), 0, refused.x509.get()); });
            sweep("another date", under, {brief, lasting}, false, [](verification const &one) { one.at(std::time(nullptr) + 30 * day); });
        }
        a_windows const here({pki().root}, purposes(CERT_ENHKEY_USAGE_PROP_ID, {szOID_PKIX_KP_CLIENT_AUTH}));
        sweep("another role", pki().client, {pki().issuer}, true, [](verification const &one) { SSL_set_connect_state(one.connection.get()); });
    };
    IN_A_PROCESS_OF_ITS_OWN(swept);
}

/**
 * @test ROOT is opened by the first verification that needs it, once a process. An opening that fails, or that cannot
 *       follow the store's changes, adds nothing, is closed, and is tried again
 */
TEST(SslWindowsTrust, RootIsOpenedOnceAndTriedAgainAfterAFailure) {
    IN_A_PROCESS_OF_ITS_OWN([] {
        a_windows const here({pki().root});
        int             tried = 0;
        for (auto const which : {call::open_root, call::follow_root, call::arm_engine})
            for (int i = 0; i < 2; ++i) {
                SCOPED_TRACE("call " + std::to_string(static_cast<int>(which)));
                windows.failing = which;
                EXPECT_EQ(client_verifies(pki().server, {pki().issuer}), nobody_trusts_it);
                EXPECT_EQ(windows.opened, ++tried);
                EXPECT_EQ(windows.held, 0);
            }
        EXPECT_EQ(windows.searched + windows.asked, 0);
        windows.failing = call::none;
        seam_followed   = 0;
        for (int i = 0; i < 3; ++i)
            EXPECT_EQ(client_verifies(pki().server, {pki().issuer}), accepted);
        EXPECT_EQ(windows.opened, ++tried);
        EXPECT_EQ(seam_followed, 1);
        EXPECT_EQ(seam_armed, 1);
    });
}

/// A store kept as Windows keeps ROOT, in a file of this test's own: a private hive, mounted for this process alone. No key
/// of the machine's registry and no store of the machine is written.
class a_root_that_changes {
public:
    explicit a_root_that_changes(std::wstring const &file) {
        EXPECT_EQ(::RegLoadAppKeyW(file.c_str(), &windows.key, KEY_ALL_ACCESS, REG_PROCESS_APPKEY, 0), ERROR_SUCCESS);
        _writer = ::CertOpenStore(CERT_STORE_PROV_REG, 0, 0, 0, windows.key);
        EXPECT_NE(_writer, nullptr);
        HCERTSTORE const reader = ::CertOpenStore(CERT_STORE_PROV_REG, 0, 0, CERT_STORE_READONLY_FLAG, windows.key);
        ::CertFreeCertificateChainEngine(windows.engine);
        CERT_CHAIN_ENGINE_CONFIG config{};
        config.cbSize         = sizeof(config);
        config.hExclusiveRoot = reader;
        EXPECT_TRUE(::CertCreateCertificateChainEngine(&config, &windows.engine));
        ::CertCloseStore(reader, 0);
    }
    a_root_that_changes(a_root_that_changes const &)            = delete;
    a_root_that_changes &operator=(a_root_that_changes const &) = delete;
    ~a_root_that_changes() {
        ::CertCloseStore(_writer, 0);
        ::RegCloseKey(std::exchange(windows.key, nullptr));
    }
    void
    add(identity const &root) {
        ::CertFreeCertificateContext(put(_writer, root.x509.get()));
    }
    void
    limit_all(limit const &limited) {
        for (PCCERT_CONTEXT one = nullptr; (one = ::CertEnumCertificatesInStore(_writer, one)) != nullptr;)
            limited(one);
    }
    void
    remove_all() {
        while (PCCERT_CONTEXT const one = ::CertEnumCertificatesInStore(_writer, nullptr))
            EXPECT_TRUE(::CertDeleteCertificateFromStore(one));
    }

private:
    HCERTSTORE _writer = nullptr;
};

/// The name of that file, for a test and the process it starts. ROOT is kept until that process ends, and the file with it:
/// it is removed here, after.
class the_file {
public:
    the_file() {
        if (char const *const given = std::getenv(_name))
            _path = given;
        else {
            _path = (std::filesystem::temp_directory_path() / ("qb-tls-root-" + std::to_string(::GetCurrentProcessId()) + ".hive")).string();
            ::_putenv_s(_name, _path.c_str());
            _ours = true;
        }
    }
    the_file(the_file const &)            = delete;
    the_file &operator=(the_file const &) = delete;
    ~the_file() {
        if (!_ours)
            return;
        ::_putenv_s(_name, "");
        for (char const *const end : {"", ".LOG1", ".LOG2"}) {
            std::error_code ignored;
            std::filesystem::remove(_path + end, ignored);
            EXPECT_FALSE(std::filesystem::exists(_path + end)) << _path << end << " is left behind";
        }
    }
    [[nodiscard]] std::wstring
    path() const {
        return std::filesystem::path(_path).wstring();
    }

private:
    static constexpr char const *_name = "QB_TEST_WINDOWS_TRUST_ROOT";
    std::string                  _path;
    bool                         _ours = false;
};

/**
 * @test ROOT changes while the program runs, its contexts made before: an authority added comes to be trusted, one
 *       removed to be trusted no more, and one that Windows comes to refuse to be refused
 */
TEST(SslWindowsTrust, RootIsFollowedWhileTheProgramRuns) {
    the_file const file;
    IN_A_PROCESS_OF_ITS_OWN([&] {
        a_windows const     here({});
        HCERTSTORE const    first = windows.root;
        a_root_that_changes root(file.path());
        auto const          client  = qb::io::ssl::Context::client();
        auto const          server  = a_server(pki().server, {pki().issuer});
        auto const          verdict = [&] {
            return handshake(client.native(), server.native()).run();
        };
        // Windows tells the store and its engine of a change a moment after it: that moment is waited for.
        auto const comes_to = [&](ended const &end) {
            auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (verdict() != end && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            EXPECT_EQ(verdict(), end);
        };
        EXPECT_EQ(verdict(), nobody_trusts_it);
        root.add(pki().root);
        comes_to(accepted);
        root.remove_all();
        comes_to(nobody_trusts_it);
        root.add(pki().root);
        comes_to(accepted);
        root.limit_all(limits()[5].set); // disallowed since yesterday
        comes_to(nobody_trusts_it);
        EXPECT_EQ(windows.opened, 1);
        windows.root = first; // ROOT itself is kept for the process
    });
}

/// What this process reads as the user's registry: a file of its own, where Windows' stores of the user are then read. No
/// key of the machine is written, and crypt32 writes nothing: a certificate is put there as the value Windows keeps it in.
/// For a process that has asked nothing of crypt32 yet, which keeps the stores it opened.
class a_registry_of_its_own {
public:
    explicit a_registry_of_its_own(std::wstring const &file) {
        EXPECT_EQ(::RegLoadAppKeyW(file.c_str(), &_users, KEY_ALL_ACCESS, REG_PROCESS_APPKEY, 0), ERROR_SUCCESS);
        HANDLE token = nullptr;
        EXPECT_TRUE(::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token));
        alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
        DWORD                    size = sizeof(user);
        LPSTR                    name = nullptr;
        EXPECT_TRUE(::GetTokenInformation(token, TokenUser, user, size, &size));
        EXPECT_TRUE(::ConvertSidToStringSidA(reinterpret_cast<TOKEN_USER const *>(user)->User.Sid, &name));
        _user = key(_users, name);
        ::LocalFree(name);
        ::CloseHandle(token);
    }
    a_registry_of_its_own(a_registry_of_its_own const &)            = delete;
    a_registry_of_its_own &operator=(a_registry_of_its_own const &) = delete;
    ~a_registry_of_its_own() {
        ::RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
        ::RegOverridePredefKey(HKEY_USERS, nullptr);
        ::RegCloseKey(_user);
        ::RegCloseKey(_users);
    }
    /// `one` in the store `where` names, as Windows keeps it: its properties, here its digest, then its encoding.
    void
    hold(std::string const &where, identity const &one) {
        unsigned char digest[SHA_DIGEST_LENGTH];
        unsigned int  length = 0;
        X509_digest(one.x509.get(), EVP_sha1(), digest, &length);
        unsigned char *der  = nullptr;
        int const      size = i2d_X509(one.x509.get(), &der);
        std::string    value, name;
        auto const     part = [&](DWORD id, unsigned char const *data, DWORD octets) {
            DWORD const head[] = {id, 1, octets};
            value.append(reinterpret_cast<char const *>(head), sizeof(head)).append(reinterpret_cast<char const *>(data), octets);
        };
        part(CERT_SHA1_HASH_PROP_ID, digest, length);
        part(32, der, static_cast<DWORD>(size)); // the certificate itself
        OPENSSL_free(der);
        for (unsigned char const octet : digest)
            for (int const half : {octet >> 4, octet & 15})
                name += "0123456789ABCDEF"[half];
        HKEY const at = key(_user, where + "\\Certificates\\" + name);
        EXPECT_EQ(::RegSetValueExA(at, "Blob", 0, REG_BINARY, reinterpret_cast<BYTE const *>(value.data()), static_cast<DWORD>(value.size())),
                  ERROR_SUCCESS);
        ::RegCloseKey(at);
    }
    /// From here this process reads it. False when what it reads as the user's `store` is not `held`, and nothing else.
    [[nodiscard]] bool
    is_read(wchar_t const *store, std::vector<identity> const &held) const {
        if (::RegOverridePredefKey(HKEY_CURRENT_USER, _user) != ERROR_SUCCESS || ::RegOverridePredefKey(HKEY_USERS, _users) != ERROR_SUCCESS)
            return false;
        HCERTSTORE const read =
            ::CertOpenStore(CERT_STORE_PROV_SYSTEM_REGISTRY_W, 0, 0,
                            CERT_SYSTEM_STORE_CURRENT_USER | CERT_STORE_OPEN_EXISTING_FLAG | CERT_STORE_READONLY_FLAG, store);
        std::size_t ours = 0, all = 0;
        for (PCCERT_CONTEXT one = nullptr; read != nullptr && (one = ::CertEnumCertificatesInStore(read, one)) != nullptr; ++all)
            for (auto const &expected : held)
                ours += same(one, expected.x509.get()) ? 1 : 0;
        if (read != nullptr)
            ::CertCloseStore(read, 0);
        return ours == held.size() && all == held.size();
    }

private:
    static HKEY
    key(HKEY in, std::string const &path) {
        HKEY made = nullptr;
        EXPECT_EQ(::RegCreateKeyExA(in, path.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &made, nullptr), ERROR_SUCCESS) << path;
        return made;
    }
    HKEY _users = nullptr, _user = nullptr;
};

/**
 * @test What Windows' store Disallowed holds, or a group policy's, is refused: the peer, its issuer, its root. So is an
 *       issuer it holds when an expired certificate of the same issuer is sent too, or is known to Windows alone. A current
 *       certificate of that issuer is another matter: Windows accepts the peer through it, and so does qb
 */
TEST(SslWindowsTrust, WhatWindowsDisallowsIsRefused) {
    the_file const file;
    auto const     judged = [&] {
        /// A chain of its own for each row: one store of Windows' is read by all.
        struct chain {
            identity      root   = made("a root", nullptr, kind::authority, -3000 * day, 3000 * day);
            identity      issuer = made("an issuer", &root, kind::authority, -900 * day, 900 * day);
            identity      twin   = made("an issuer", &root, kind::authority, -1800 * day, -day, &issuer);
            identity      other  = made("an issuer", &root, kind::authority, -800 * day, 800 * day, &issuer);
            in_both_roles peer{issuer, -100 * day, 200 * day};
        };
        chain const           nothing, of_the_peer, of_the_issuer, of_the_root, of_the_twin, of_the_held_twin, of_the_policy, of_the_other;
        std::vector<identity> banned{of_the_peer.peer.server, of_the_peer.peer.client, of_the_issuer.issuer, of_the_root.root,
                                     of_the_twin.issuer,      of_the_held_twin.issuer, of_the_other.issuer};
        a_registry_of_its_own ours(file.path());
        for (auto const &one : banned)
            ours.hold("Software\\Microsoft\\SystemCertificates\\Disallowed", one);
        ours.hold("Software\\Policies\\Microsoft\\SystemCertificates\\Disallowed", of_the_policy.issuer);
        ours.hold("Software\\Microsoft\\SystemCertificates\\CA", of_the_held_twin.twin);
        if (!ours.is_read(L"Disallowed", banned) || !ours.is_read(L"CA", {of_the_held_twin.twin})) {
            ADD_FAILURE() << "this process reads other stores than its own: nothing is asked of them";
            return;
        }
        struct {
            char const           *name;
            chain const          &of;
            std::vector<identity> sent;
            bool                  trusted;
        } const rows[] = {
            {"nothing is disallowed", nothing, {nothing.issuer}, true},
            {"nothing is disallowed, the issuer sent is expired", nothing, {nothing.twin}, false},
            {"nothing is disallowed, an expired issuer is sent too", nothing, {nothing.issuer, nothing.twin}, true},
            {"the peer", of_the_peer, {of_the_peer.issuer}, false},
            {"the issuer", of_the_issuer, {of_the_issuer.issuer}, false},
            {"the root", of_the_root, {of_the_root.issuer}, false},
            {"the issuer, an expired one sent after it", of_the_twin, {of_the_twin.issuer, of_the_twin.twin}, false},
            {"the issuer, an expired one sent before it", of_the_twin, {of_the_twin.twin, of_the_twin.issuer}, false},
            {"the issuer, an expired one in Windows' store alone", of_the_held_twin, {of_the_held_twin.issuer}, false},
            {"the issuer, a current one sent after it", of_the_other, {of_the_other.issuer, of_the_other.other}, true},
            {"the issuer, a current one sent before it", of_the_other, {of_the_other.other, of_the_other.issuer}, true},
            {"the issuer, by a policy", of_the_policy, {of_the_policy.issuer}, false},
            {"the issuer, by a policy, an expired one sent too", of_the_policy, {of_the_policy.issuer, of_the_policy.twin}, false},
        };
        for (auto const &row : rows) {
            SCOPED_TRACE(row.name);
            a_windows const here({row.of.root});
            row.of.peer.end(row.trusted ? accepted : nobody_trusts_it, row.sent, row.trusted);
        }
    };
    IN_A_PROCESS_OF_ITS_OWN(judged);
}

/**
 * @test Many threads released together on one context: each peer accepted, ROOT opened once
 */
TEST(SslWindowsTrust, ThreadsShareOneContext) {
    IN_A_PROCESS_OF_ITS_OWN([] {
        a_windows const          here({pki().root});
        auto const               client = qb::io::ssl::Context::client();
        auto const               server = a_server(pki().server, {pki().issuer});
        constexpr int            count  = 32;
        std::latch               together(count);
        std::atomic<int>         good{0};
        std::vector<std::thread> threads;
        for (int i = 0; i < count; ++i)
            threads.emplace_back([&] {
                together.arrive_and_wait();
                for (int k = 0; k < 4; ++k)
                    good += handshake(client.native(), server.native()).run() == accepted ? 1 : 0;
            });
        for (auto &one : threads)
            one.join();
        EXPECT_EQ(good, count * 4);
        EXPECT_EQ(windows.opened, 1);
        EXPECT_EQ(windows.asked, count * 4);
    });
}

// =============================================================================
// THE THREE PLACES THAT ASK FOR IT
// =============================================================================

/**
 * @test A TLS socket with no context of the program's trusts what Windows trusts, or what SSL_CERT_FILE names and nothing else
 */
TEST(SslWindowsTrust, ASocketsOwnContextTrustsWindows) {
    auto const shaken = [] {
        qb::io::tcp::ssl::socket client;
        EXPECT_EQ(client.init_client("localhost"), 0);
        auto const                                      server = a_server(pki().server, {pki().issuer});
        SSL *const                                      ours   = client.ssl_handle();
        std::unique_ptr<SSL, decltype(&SSL_free)> const theirs{SSL_new(server.native()), &SSL_free};
        BIO                                            *near_end = nullptr, *far_end = nullptr;
        BIO_new_bio_pair(&near_end, 0, &far_end, 0);
        SSL_set_bio(ours, near_end, near_end);
        SSL_set_bio(theirs.get(), far_end, far_end);
        SSL_set_accept_state(theirs.get());
        char octet = 0;
        for (int i = 0; i < 16 && !(SSL_is_init_finished(ours) && SSL_is_init_finished(theirs.get())) && client.read(&octet, 1) >= 0; ++i)
            SSL_do_handshake(theirs.get());
        ERR_clear_error();
        return ended{SSL_is_init_finished(ours) == 1, SSL_get_verify_result(ours)};
    };
    {
        a_windows const here({pki().root});
        EXPECT_EQ(shaken(), accepted);
    }
    {
        a_windows const here({});
        EXPECT_EQ(shaken(), nobody_trusts_it);
    }
    a_windows const here({pki().root});
    a_file_of const others(made("an authority of the program's", nullptr, kind::authority, -day, day).x509.get()), root(pki().root.x509.get());
    ::_putenv_s(X509_get_default_cert_file_env(), others.path().c_str());
    EXPECT_EQ(shaken(), nobody_trusts_it) << "SSL_CERT_FILE is trusted alone";
    ::_putenv_s(X509_get_default_cert_file_env(), root.path().c_str());
    EXPECT_EQ(shaken(), accepted);
    EXPECT_EQ(windows.asked, 0);
}

#ifdef QB_HAS_QUIC
/**
 * @test A QUIC client trusts what Windows trusts, or what SSL_CERT_FILE names and nothing else
 */
TEST(SslWindowsTrust, AQuicClientTrustsWindows) {
    using qb::io::test::generated_identity;
    generated_identity const root("qb quic root", nullptr, generated_identity::role::authority), leaf("localhost", &root);
    ASSERT_TRUE(root.ok() && leaf.ok());
    auto const connects = [&] {
        qb::io::endpoint const   server_address{"127.0.0.1", 4433}, client_address{"127.0.0.1", 54321};
        qb::io::quic::tls_config of_server, of_client;
        of_server.certificate_file = leaf.cert();
        of_server.private_key_file = leaf.key();
        of_client.server_name      = "localhost";
        auto const server = qb::io::quic::make_native_backend(), client = qb::io::quic::make_native_backend();
        server->start_server(server_address, {"h3"}, of_server);
        client->start_client(client_address, server_address, {"h3"}, of_client);
        auto const step = [](qb::io::quic::backend &from, qb::io::quic::backend &to) {
            if (auto const now = std::chrono::steady_clock::now(); !from.wants_write() && from.next_timeout() <= now)
                from.on_timeout(now);
            if (from.wants_write())
                qb::io::test::deliver_quic_packets(from, to);
        };
        auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < deadline) {
            step(*client, *server);
            step(*server, *client);
            for (auto const &event : client->drain_events()) {
                if (event.type == qb::io::quic::backend_event::kind::connected)
                    return true;
                if (event.type == qb::io::quic::backend_event::kind::connection_closed)
                    return false;
            }
        }
        ADD_FAILURE() << "the handshake neither completed nor was refused";
        return false;
    };
    X509_up_ref(root.x509());
    identity const authority{{root.x509(), &X509_free}, nullptr};
    {
        a_windows const here({authority});
        EXPECT_TRUE(connects());
        EXPECT_EQ(windows.asked, 1);
    }
    {
        a_windows const here({});
        EXPECT_FALSE(connects());
    }
    a_windows const here({authority});
    a_file_of const others(made("an authority of the program's", nullptr, kind::authority, -day, day).x509.get()), its(authority.x509.get());
    ::_putenv_s(X509_get_default_cert_file_env(), others.path().c_str());
    EXPECT_FALSE(connects()) << "SSL_CERT_FILE is trusted alone";
    ::_putenv_s(X509_get_default_cert_file_env(), its.path().c_str());
    EXPECT_TRUE(connects());
    EXPECT_EQ(windows.asked, 0);
}
#endif

} // namespace ssl_windows_trust_test
