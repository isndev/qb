/**
 * @file qb/io/tcp/ssl/windows_trust.cpp
 * @brief The authorities Windows trusts, given to OpenSSL's verification of a TLS peer (windows_trust.h)
 *
 * Compiled on Windows alone, an object of its own in qb-io: src/qb/io/CMakeLists.txt.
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
 * @ingroup SSL
 */

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <windows.h>
#include <wincrypt.h>
#include <openssl/err.h>
#include <openssl/x509v3.h>
#include <qb/io/crypto.h> // qb::detail::openssl_error_scope
#include "windows_trust.h"

namespace qb::io::ssl::detail {

namespace {

/// Frees what it is given, by its type: every handle and every certificate here is held by an `owned`.
struct freed {
    void
    operator()(void *store) const noexcept {
        ::CertCloseStore(store, 0);
    }
    void
    operator()(CERT_CONTEXT const *certificate) const noexcept {
        ::CertFreeCertificateContext(certificate);
    }
    void
    operator()(CERT_CHAIN_CONTEXT const *chain) const noexcept {
        ::CertFreeCertificateChain(chain);
    }
    void
    operator()(X509 *certificate) const noexcept {
        X509_free(certificate);
    }
    void
    operator()(STACK_OF(X509) * certificates) const noexcept {
        sk_X509_pop_free(certificates, X509_free);
    }
    void
    operator()(unsigned char *encoded) const noexcept {
        OPENSSL_free(encoded);
    }
};
template <typename T>
using owned = std::unique_ptr<T, freed>;

/// Appends `certificate` and the reference it holds; false, and the reference dropped, when OpenSSL has no memory for it.
bool
append(STACK_OF(X509) * to, X509 *certificate) noexcept {
    owned<X509> held{certificate};
    if (sk_X509_push(to, certificate) <= 0)
        return false;
    static_cast<void>(held.release());
    return true;
}

/// ROOT, the store of the authorities Windows trusts, the user's and the machine's: read, never written. Opened by the
/// first verification that needs it -- the call takes longer than a handshake -- and kept for the process, never closed:
/// a connection may still verify its peer while the process ends.
///
/// A program runs for months, and an administrator changes ROOT meanwhile. The store is told to follow (AUTO_RESYNC): its
/// searches see a change once Windows has told this process of it, milliseconds later, more on a machine whose cores are all
/// taken. So is Windows' engine, which judges the limits of an authority: an engine sees no change of its stores before its
/// first CertResyncCertificateChainEngine(), and each one after. Without both, what is no longer trusted could be trusted
/// until the process ends: the opening has then failed. A failed one is tried again by the next verification.
HCERTSTORE
root_store() noexcept {
    static std::atomic<HCERTSTORE> opened{nullptr};
    static SRWLOCK                 opening = SRWLOCK_INIT;
    if (HCERTSTORE const store = opened.load(std::memory_order_acquire); store != nullptr)
        return store;
    ::AcquireSRWLockExclusive(&opening);
    if (opened.load(std::memory_order_relaxed) == nullptr) {
        owned<void> store{::CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0,
                                          CERT_SYSTEM_STORE_CURRENT_USER | CERT_STORE_OPEN_EXISTING_FLAG | CERT_STORE_READONLY_FLAG, L"ROOT")};
        if (store && ::CertControlStore(store.get(), 0, CERT_STORE_CTRL_AUTO_RESYNC, nullptr) && ::CertResyncCertificateChainEngine(nullptr))
            opened.store(store.release(), std::memory_order_release);
    }
    HCERTSTORE const store = opened.load(std::memory_order_relaxed);
    ::ReleaseSRWLockExclusive(&opening);
    return store;
}

/// Whether ROOT holds an authority of the name `certificate` gives as its issuer.
bool
root_names_the_issuer(HCERTSTORE roots, X509 *certificate) noexcept {
    unsigned char const *der  = nullptr;
    std::size_t          size = 0;
    if (X509_NAME_get0_der(X509_get_issuer_name(certificate), &der, &size) != 1)
        return false;
    CERT_NAME_BLOB name{static_cast<DWORD>(size), const_cast<BYTE *>(der)};
    return owned<CERT_CONTEXT const>{::CertFindCertificateInStore(roots, X509_ASN_ENCODING, 0, CERT_FIND_SUBJECT_NAME, &name, nullptr)}
           != nullptr;
}

/// The issuer of `of` that the context holds, or null; `ends` is set when OpenSSL ends a chain there: an authority the
/// context trusts, or a search that failed. What the search queues goes with it, not with those after: OpenSSL's queue
/// keeps fifteen entries and drops the oldest, which is the handshake's and the one SSL_get_error() reads. OpenSSL 3.0
/// queues four a search for default locations that are not there.
owned<X509>
held_issuer(X509_STORE_CTX *ctx, X509 *of, bool of_a_client, bool &ends) noexcept {
    X509 *found  = nullptr;
    int   answer = 0;
    {
        qb::detail::openssl_error_scope const errors;
        answer = X509_STORE_CTX_get1_issuer(&found, ctx, of);
    }
    owned<X509> issuer{answer > 0 ? found : nullptr};
    ends = answer < 0
           || (issuer
               && ((X509_VERIFY_PARAM_get_flags(X509_STORE_CTX_get0_param(ctx)) & X509_V_FLAG_PARTIAL_CHAIN) != 0
                   || X509_check_trust(found, of_a_client ? X509_TRUST_SSL_CLIENT : X509_TRUST_SSL_SERVER, 0) != X509_TRUST_UNTRUSTED));
    return issuer;
}

/// What a verification keeps with it, each at a place of its own.
enum class kept { windows_answer, held };
template <kept What>
int
place() noexcept {
    static int const index = X509_STORE_CTX_get_ex_new_index(0, nullptr, nullptr, nullptr, nullptr);
    return index;
}

/// The first certificate the peer sent that issued `of`, or null.
X509 *
sent_issuer(X509_STORE_CTX *ctx, X509 *of) noexcept {
    STACK_OF(X509) *const sent   = X509_STORE_CTX_get0_untrusted(ctx);
    auto const            issued = X509_STORE_CTX_get_check_issued(ctx); // what OpenSSL links two certificates by
    for (int i = 0; i < sk_X509_num(sent); ++i)
        if (issued(ctx, of, sk_X509_value(sent, i)))
            return sk_X509_value(sent, i);
    return nullptr;
}

/// Whether the peer sent more certificates than the connection takes, SSL_get_max_cert_list(). OpenSSL refuses such a
/// message before it verifies anything; one of its versions can miss it when the certificates came compressed. What a
/// handshake lets through uncompressed is never above: the message holds these octets and more.
bool
more_than_taken(X509_STORE_CTX *ctx, SSL *connection) noexcept {
    STACK_OF(X509) *const sent   = X509_STORE_CTX_get0_untrusted(ctx);
    std::int64_t          octets = 0;
    for (int i = 0; i < sk_X509_num(sent); ++i)
        octets += i2d_X509(sk_X509_value(sent, i), nullptr);
    return octets > SSL_get_max_cert_list(connection);
}

/// Whether the certificates the peer sent lead from its own, whose issuer the context does not hold, to an authority the
/// context trusts. These are the searches OpenSSL is about to make, in its order: what they find is kept for it, and
/// answered_ahead() gives it, so that a program that names its own authorities pays no search more than before.
bool
leads_to_a_held_authority(X509_STORE_CTX *ctx, bool of_a_client) noexcept {
    X509 *of = X509_STORE_CTX_get0_cert(ctx);
    for (int left = sk_X509_num(X509_STORE_CTX_get0_untrusted(ctx)); left > 0; --left) {
        X509 *const next = sent_issuer(ctx, of);
        if (next == nullptr || next == of)
            return false;
        bool ends = false;
        if (auto issuer = held_issuer(ctx, next, of_a_client, ends); issuer || ends) {
            if (ends && issuer && X509_STORE_CTX_set_ex_data(ctx, place<kept::held>(), issuer.get()) == 1)
                static_cast<void>(issuer.release());
            return ends;
        }
        of = next;
    }
    return false;
}

/// The search for the issuer of `of`, when leads_to_a_held_authority() made it: its answer, or -1 for one it did not make.
/// It searched for each certificate from the peer's own to the first that the authority it kept issued.
int
answered_ahead(X509 **issuer, X509_STORE_CTX *ctx, X509 const *of) noexcept {
    auto *const held = static_cast<X509 *>(X509_STORE_CTX_get_ex_data(ctx, place<kept::held>()));
    if (held == nullptr)
        return -1;
    auto const issued = X509_STORE_CTX_get_check_issued(ctx);
    X509      *one    = X509_STORE_CTX_get0_cert(ctx);
    for (int left = sk_X509_num(X509_STORE_CTX_get0_untrusted(ctx)); one != nullptr && left >= 0; --left, one = sent_issuer(ctx, one)) {
        bool const last = issued(ctx, one, held) != 0;
        if (one == of && last)
            return *issuer = held, X509_up_ref(held) == 1 ? 1 : -1;
        if (one == of || last)
            return one == of ? 0 : -1;
    }
    return -1;
}

/// The certificates a chain of the peer can go through, the peer's own first: those it sent and those the context holds,
/// each the issuer of one before it. Null when one of its chains ends at an authority the context trusts: OpenSSL finds it
/// as if Windows were not there. Null on a failure too.
owned<STACK_OF(X509)>
chain_of_the_peer(X509_STORE_CTX *ctx, bool of_a_client) noexcept {
    X509 *const           peer   = X509_STORE_CTX_get0_cert(ctx);
    auto const            issued = X509_STORE_CTX_get_check_issued(ctx);
    owned<STACK_OF(X509)> found{sk_X509_new_null()}, left{X509_chain_up_ref(X509_STORE_CTX_get0_untrusted(ctx))};
    if (peer == nullptr || !found || !left || X509_up_ref(peer) != 1 || !append(found.get(), peer))
        return nullptr;
    for (int i = 0; i < sk_X509_num(found.get()); ++i) {
        X509 *const of   = sk_X509_value(found.get(), i);
        bool        ends = false;
        if (auto issuer = held_issuer(ctx, of, of_a_client, ends); ends)
            return nullptr;
        else if (issuer && sk_X509_find(found.get(), issuer.get()) < 0 && !append(found.get(), issuer.release()))
            return nullptr;
        for (int j = 0; j < sk_X509_num(left.get());)
            if (!issued(ctx, of, sk_X509_value(left.get(), j)))
                ++j;
            else if (!append(found.get(), sk_X509_delete(left.get(), j)))
                return nullptr;
    }
    return found;
}

/// The root of a chain Windows built, ROOT's own copy of it, or null. Each root given ends a chain that Windows accepts whole
/// for that role at that date, or one it refuses for the date of the peer's own certificate alone, which OpenSSL refuses by
/// itself, unless the program told it to read no date.
///
/// Proof: OpenSSL may verify another chain than this one, through another certificate of the same issuer. The peer's own is
/// in each of them, and OpenSSL reads its dates. A date on any other, the root included, is one OpenSSL may never read: no
/// root is given for it.
owned<X509>
root_trusted_by(CERT_CHAIN_CONTEXT const *chain, HCERTSTORE roots, bool of_a_client) noexcept {
    if (chain->cChain != 1 || (chain->TrustStatus.dwErrorStatus & ~static_cast<DWORD>(CERT_TRUST_IS_NOT_TIME_VALID)) != 0)
        return nullptr;
    // From the peer's certificate to the root, one alone being both. A second path would be that of a signed list's signer.
    CERT_SIMPLE_CHAIN const *const path = chain->rgpChain[0];
    for (DWORD i = 1; i < path->cElement; ++i)
        if (path->rgpElement[i]->TrustStatus.dwErrorStatus != 0)
            return nullptr;
    SSL_EXTRA_CERT_CHAIN_POLICY_PARA tls{}; // with no server name: OpenSSL compares it, with its own code
    tls.cbSize     = sizeof(tls);
    tls.dwAuthType = of_a_client ? AUTHTYPE_CLIENT : AUTHTYPE_SERVER;
    tls.fdwChecks  = 0x00002000; // SECURITY_FLAG_IGNORE_CERT_DATE_INVALID (wininet.h)
    CERT_CHAIN_POLICY_PARA asked{};
    asked.cbSize            = sizeof(asked);
    asked.pvExtraPolicyPara = &tls;
    CERT_CHAIN_POLICY_STATUS answer{};
    answer.cbSize = sizeof(answer);
    if (!::CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, chain, &asked, &answer) || answer.dwError != 0)
        return nullptr;
    owned<CERT_CONTEXT const> const root{::CertFindCertificateInStore(roots, X509_ASN_ENCODING, 0, CERT_FIND_EXISTING,
                                                                      path->rgpElement[path->cElement - 1]->pCertContext, nullptr)};
    if (!root)
        return nullptr;
    unsigned char const *der = root->pbCertEncoded;
    return owned<X509>{d2i_X509(nullptr, &der, static_cast<long>(root->cbCertEncoded))};
}

/// The date OpenSSL verifies at when the program chose one, for Windows to judge at. False when Windows cannot be told it.
bool
date_of(X509_STORE_CTX *ctx, FILETIME &date, FILETIME *&chosen) noexcept {
    X509_VERIFY_PARAM const *const param = X509_STORE_CTX_get0_param(ctx);
    chosen                               = nullptr; // now
    if ((X509_VERIFY_PARAM_get_flags(const_cast<X509_VERIFY_PARAM *>(param)) & X509_V_FLAG_USE_CHECK_TIME) == 0)
        return true;
    constexpr std::int64_t from_1601_to_1970 = 11644473600, end_of_9999 = 253402300799;
    std::int64_t const     seconds = X509_VERIFY_PARAM_get_time(param);
    if (seconds < -from_1601_to_1970 || seconds > end_of_9999)
        return false;
    auto const ticks    = static_cast<std::uint64_t>(seconds + from_1601_to_1970) * 10'000'000u;
    date.dwLowDateTime  = static_cast<DWORD>(ticks);
    date.dwHighDateTime = static_cast<DWORD>(ticks >> 32);
    chosen              = &date;
    return true;
}

/// The roots Windows trusts the peer for, or null: none, or a failure. Windows is asked once a verification.
owned<STACK_OF(X509)>
roots_windows_trusts(X509_STORE_CTX *ctx, bool of_a_client) noexcept {
    auto const chain_certificates = chain_of_the_peer(ctx, of_a_client);
    if (!chain_certificates)
        return nullptr;
    HCERTSTORE const roots = root_store();
    if (roots == nullptr)
        return nullptr;
    int const count = sk_X509_num(chain_certificates.get());
    bool      named = false;
    for (int i = 0; i < count && !named; ++i)
        named = root_names_the_issuer(roots, sk_X509_value(chain_certificates.get(), i));
    if (!named)
        return nullptr;

    owned<void> const         shown{::CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, nullptr)};
    owned<CERT_CONTEXT const> peer;
    if (!shown)
        return nullptr;
    for (int i = 0; i < count; ++i) {
        unsigned char             *der  = nullptr;
        int const                  size = i2d_X509(sk_X509_value(chain_certificates.get(), i), &der);
        owned<unsigned char> const encoded{der};
        CERT_CONTEXT const        *added = nullptr;
        if (size <= 0
            || !::CertAddEncodedCertificateToStore(shown.get(), X509_ASN_ENCODING, der, static_cast<DWORD>(size), CERT_STORE_ADD_ALWAYS,
                                                   i == 0 ? &added : nullptr))
            return nullptr;
        if (i == 0)
            peer.reset(added);
    }

    FILETIME date, *chosen = nullptr;
    if (!date_of(ctx, date, chosen))
        return nullptr;
    LPSTR           usage = const_cast<LPSTR>(of_a_client ? szOID_PKIX_KP_CLIENT_AUTH : szOID_PKIX_KP_SERVER_AUTH);
    CERT_CHAIN_PARA role{};
    role.cbSize                     = sizeof(role);
    role.RequestedUsage.dwType      = USAGE_MATCH_TYPE_OR;
    role.RequestedUsage.Usage       = {1, &usage};
    CERT_CHAIN_CONTEXT const *built = nullptr;
    if (!::CertGetCertificateChain(nullptr, peer.get(), chosen, shown.get(), &role,
                                   CERT_CHAIN_CACHE_ONLY_URL_RETRIEVAL | CERT_CHAIN_DISABLE_AUTH_ROOT_AUTO_UPDATE
                                       | CERT_CHAIN_RETURN_LOWER_QUALITY_CONTEXTS,
                                   nullptr, &built))
        return nullptr;
    owned<CERT_CHAIN_CONTEXT const> const chain{built};
    owned<STACK_OF(X509)>                 trusted{sk_X509_new_null()};
    if (!trusted)
        return nullptr;
    // The chain Windows prefers, then the others it can build: each is judged on its own.
    for (DWORD i = 0; i <= chain->cLowerQualityChainContext; ++i)
        if (auto root = root_trusted_by(i == 0 ? chain.get() : chain->rgpLowerQualityChainContext[i - 1], roots, of_a_client))
            if (!append(trusted.get(), root.release()))
                return nullptr;
    return trusted;
}

/// Kept in place of a stack when nothing is to be added.
char nothing_added = 0;

/// The search for the issuer of `of`, a certificate of the chain OpenSSL builds. `Certificate` is const from OpenSSL 4.0.
template <typename Certificate>
int
find_issuer(X509 **issuer, X509_STORE_CTX *ctx, Certificate *of) noexcept {
    if (int const known = answered_ahead(issuer, ctx, of); known >= 0)
        return known;
    if (int const held = X509_STORE_CTX_get1_issuer(issuer, ctx, of); held != 0)
        return held;
    auto *const connection = static_cast<SSL *>(X509_STORE_CTX_get_ex_data(ctx, SSL_get_ex_data_X509_STORE_CTX_idx()));
    if (connection == nullptr) // no peer, and no bound to hold it to: a chain of this side's, or one the program verifies itself
        return 0;
    void *answer = X509_STORE_CTX_get_ex_data(ctx, place<kept::windows_answer>());
    if (answer == nullptr) {
        // Nothing of what is called here is the handshake's: neither an entry of the thread's OpenSSL queue nor its last error.
        DWORD const last_error  = ::GetLastError();
        bool const  of_a_client = SSL_is_server(connection) != 0;
        {
            qb::detail::openssl_error_scope const errors;
            bool const                            too_many = more_than_taken(ctx, connection);
            if (too_many || !leads_to_a_held_authority(ctx, of_a_client)) {
                auto roots = too_many ? nullptr : roots_windows_trusts(ctx, of_a_client);
                answer     = roots ? static_cast<void *>(roots.get()) : &nothing_added;
                if (X509_STORE_CTX_set_ex_data(ctx, place<kept::windows_answer>(), answer) == 1)
                    static_cast<void>(roots.release());
                else
                    answer = &nothing_added;
            }
        }
        ::SetLastError(last_error);
        if (answer == nullptr)
            return 0;
    }
    if (answer == &nothing_added)
        return 0;
    auto *const roots  = static_cast<STACK_OF(X509) *>(answer);
    auto const  issued = X509_STORE_CTX_get_check_issued(ctx);
    for (int i = 0; i < sk_X509_num(roots); ++i)
        if (X509 *const root = sk_X509_value(roots, i); issued(ctx, of, root) == 1 && X509_up_ref(root) == 1) {
            *issuer = root;
            return 1;
        }
    return 0;
}

/// The end of a verification: what it kept goes.
int
forget(X509_STORE_CTX *ctx) noexcept {
    void *const answer = X509_STORE_CTX_get_ex_data(ctx, place<kept::windows_answer>());
    if (answer != nullptr && answer != &nothing_added)
        sk_X509_pop_free(static_cast<STACK_OF(X509) *>(answer), X509_free);
    if (answer != nullptr)
        X509_STORE_CTX_set_ex_data(ctx, place<kept::windows_answer>(), nullptr);
    if (auto *const held = static_cast<X509 *>(X509_STORE_CTX_get_ex_data(ctx, place<kept::held>())); held != nullptr) {
        X509_free(held);
        X509_STORE_CTX_set_ex_data(ctx, place<kept::held>(), nullptr);
    }
    return 1;
}

} // namespace

int
load_default_trust(SSL_CTX *ctx) noexcept {
    int const answer = SSL_CTX_set_default_verify_paths(ctx);
    if (answer != 1 || std::getenv(X509_get_default_cert_file_env()) != nullptr || std::getenv(X509_get_default_cert_dir_env()) != nullptr)
        return answer;
    X509_STORE *const store = SSL_CTX_get_cert_store(ctx);
    if (X509_STORE_get_get_issuer(store) == nullptr && X509_STORE_get_cleanup(store) == nullptr) {
        X509_STORE_set_get_issuer(store, find_issuer);
        X509_STORE_set_cleanup(store, forget);
    }
    return answer;
}

} // namespace qb::io::ssl::detail
