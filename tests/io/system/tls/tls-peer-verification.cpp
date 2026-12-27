/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/tls/tls-peer-verification.cpp
 * @brief Secure-by-default TLS: a verifying client rejects the self-signed server; set_insecure opts out.
 *
 * Promoted from test-async-io.cpp's `SSLPeerVerificationSecureByDefault`, this is the MITM-hardening
 * lock-in for `qb::io::tcp::ssl::socket`: qb-io builds its client `SSL_CTX` with `SSL_VERIFY_PEER` and
 * hostname checking enabled, so a default client MUST fail the handshake against the self-signed test
 * certificate, and `set_insecure()` MUST be the only way to opt out. The negative path (verify-on vs
 * self-signed) was previously untested at the socket level — it is asserted here, alongside the
 * positive `set_insecure()` success, and additionally the diagnosable error string the failed
 * handshake leaves behind.
 *
 * A server's identity is its certificate CHAIN (Huly QB-611): a verifying client that trusts only the root
 * reaches it through the intermediate the server's certificate file holds -- loaded by `Context::server`
 * (`Context::identity`), by the raw `create_server_context`, and on the client side of mutual TLS by
 * `configure_client_certificate`. Those chains are generated in memory and pumped on the test thread
 * (`tls_pump.h`); the same leaf served without its intermediate is the control that the verification was
 * not relaxed.
 *
 * A server that `configure_mtls()` or `configure_mtls_server_context()` set up requires a client certificate, and
 * `SSL_VERIFY_PEER` written as the mode makes it optional (Huly QB-1384).
 *
 * De-flake: the original used a fixed port (64388) and an acceptor that
 * looped 400×2ms while busy-driving each handshake 200×1ms, then slept a flat 80ms before connecting.
 * Here the listener binds `:0` (ephemeral), the acceptor is deadline-bounded and best-effort drives
 * whichever client connects, and the test waits on an explicit `acceptor_ready` flag rather than a
 * blind sleep. The acceptor is always joined via an RAII guard.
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

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include <openssl/err.h>
#include <openssl/ssl.h>

#include <gtest/gtest.h>

#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/ssl/listener.h>
#include <qb/io/tcp/ssl/socket.h>

#include "../../shared/ssl_fixtures.h"
#include "../../shared/tls_pump.h"

using namespace std::chrono_literals;

using qb::io::test::complete_tls_handshake;
using qb::io::test::generated_identity;
using qb::io::test::open_tls_connection;
using qb::io::test::require_ssl_files;
using qb::io::test::ssl_resource_path;
using qb::io::test::tls_pair;
using qb::io::test::tls_round_trip;

namespace {

// Best-effort, deadline-bounded server acceptor for a self-signed TLS server. It
// accepts whichever clients connect and drives each handshake until completion,
// fatal error (the verifying client rejecting the cert), or a short per-connection
// deadline. Runs until `stop` is set; signals `ready` once it is in its loop.
class self_signed_acceptor {
public:
    self_signed_acceptor(qb::io::tcp::ssl::listener &listener, std::atomic<bool> &ready, std::atomic<bool> &stop)
        : _stop(stop)
        , _thread([&listener, &ready, &stop] {
            listener.set_nonblocking(true);
            ready = true;
            while (!stop.load()) {
                qb::io::tcp::ssl::socket server_socket;
                if (listener.accept(server_socket) != 0) {
                    std::this_thread::sleep_for(2ms);
                    continue;
                }
                const auto deadline = std::chrono::steady_clock::now() + 30s;
                while (!server_socket.handshake_complete() && std::chrono::steady_clock::now() < deadline) {
                    if (server_socket.handshake_status() < 0) {
                        break; // peer aborted (e.g. the verifying client rejecting our cert)
                    }
                    std::this_thread::sleep_for(1ms);
                }
            }
        }) {}

    self_signed_acceptor(const self_signed_acceptor &)            = delete;
    self_signed_acceptor &operator=(const self_signed_acceptor &) = delete;

    void
    join() {
        if (_thread.joinable()) {
            _thread.join();
        }
    }

    ~self_signed_acceptor() {
        _stop.store(true);
        join();
    }

private:
    std::atomic<bool> &_stop;
    std::thread        _thread;
};

// A certificate chain file: the leaf's PEM, then its issuer's -- the order a server's certificate file holds
// them in. Written next to the leaf's own file and removed with the object.
class chain_file {
    std::string _path;
    bool        _ok{false};

public:
    chain_file(const generated_identity &leaf, const generated_identity &issuer)
        : _path(leaf.cert() + "-chain.pem") {
        std::ofstream out(_path, std::ios::binary | std::ios::trunc);
        std::ifstream first(leaf.cert(), std::ios::binary);
        std::ifstream second(issuer.cert(), std::ios::binary);
        out << first.rdbuf() << second.rdbuf();
        _ok = static_cast<bool>(out);
    }

    chain_file(const chain_file &)            = delete;
    chain_file &operator=(const chain_file &) = delete;

    ~chain_file() {
        std::remove(_path.c_str());
    }

    [[nodiscard]] bool
    ok() const noexcept {
        return _ok;
    }

    [[nodiscard]] const std::string &
    path() const noexcept {
        return _path;
    }
};

// A client that verifies for real and trusts `anchor` (beside the system store): every certificate between
// `anchor` and the server's leaf is the server's to present.
tls_pair
verifying_pair(const generated_identity &anchor) {
    return tls_pair{qb::io::tcp::ssl::socket{qb::io::ssl::Context::client().trust(anchor.cert())}};
}

// What an end of a refused connection is told once it reads: OpenSSL's reason, or the socket's error when there is none.
struct refusal {
    int reason;
    int system_error;
};
refusal
refusal_told_to(qb::io::tcp::ssl::socket &end) {
    char       octet;
    const auto deadline = std::chrono::steady_clock::now() + 30s;
    while (end.read(&octet, 1) >= 0 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(1ms);
    const int error = qb::io::socket::get_last_errno();
    return {ERR_GET_REASON(static_cast<unsigned long>(static_cast<unsigned int>(end.tls_failure().value()))), error};
}

// SSL_CERT_FILE of this process, in the C library's environment OpenSSL reads it from: setenv() and unsetenv() where
// POSIX gives them; on Windows _putenv_s(), where an empty value removes the name. A null @p value removes it.
void
assign_ssl_cert_file(char const *value) {
#ifdef _WIN32
    static_cast<void>(::_putenv_s("SSL_CERT_FILE", value ? value : ""));
#else
    if (value)
        ::setenv("SSL_CERT_FILE", value, 1);
    else
        ::unsetenv("SSL_CERT_FILE");
#endif
}

} // namespace

TEST(TlsPeerVerification, SecureByDefaultRejectsSelfSignedAndInsecureOptsOut) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    qb::io::tcp::ssl::listener listener;
    auto                       tls = qb::io::ssl::Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"));
    ASSERT_TRUE(tls.ok());
    listener.init(std::move(tls));
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::atomic<bool>    ready{false};
    std::atomic<bool>    stop{false};
    self_signed_acceptor acceptor(listener, ready, stop);

    while (!ready.load()) {
        std::this_thread::sleep_for(1ms);
    }

    // 1) Default (verifying) client MUST fail against the self-signed cert, and
    //    must leave a diagnosable verification error behind.
    {
        qb::io::tcp::ssl::socket verifying_client;
        ASSERT_TRUE(verifying_client.verify_peer()) << "client must be secure-by-default";
        ASSERT_TRUE(verifying_client.set_sni_hostname("localhost"));
        const int ret = verifying_client.connect_v4("localhost", port);
        EXPECT_NE(ret, 0) << "secure-by-default client accepted a self-signed certificate (MITM hole)";
        EXPECT_FALSE(verifying_client.handshake_complete());
        const auto refusal = static_cast<unsigned long>(static_cast<unsigned int>(verifying_client.tls_failure().value()));
        EXPECT_EQ(ERR_GET_REASON(refusal), SSL_R_CERTIFICATE_VERIFY_FAILED)
            << "refused for something else than its certificate: " << verifying_client.tls_failure_message();
    }

    // 2) set_insecure() client MUST connect to the very same server.
    {
        qb::io::tcp::ssl::socket insecure_client;
        insecure_client.set_insecure();
        const int ret = insecure_client.connect_v4("127.0.0.1", port);
        EXPECT_EQ(ret, 0) << "set_insecure() failed to opt out of verification";
        EXPECT_TRUE(insecure_client.handshake_complete());
        insecure_client.disconnect();
    }

    stop = true;
    listener.disconnect();
    acceptor.join();
}

// A server presents the whole chain its certificate file holds (Huly QB-611). Every loader read only the
// file's first certificate, so a server whose certificate an intermediate issued presented a chain no
// verifying client could complete ("unable to get local issuer certificate"). Both server loaders, then the
// control: the same leaf without its intermediate is still refused -- the loaders take what the file holds,
// the verification is untouched.
TEST(TlsPeerVerification, AServerPresentsTheWholeChainItsCertificateFileHolds) {
    const generated_identity root{"qb-chain-root", nullptr, generated_identity::role::authority};
    const generated_identity intermediate{"qb-chain-intermediate", &root, generated_identity::role::authority};
    const generated_identity leaf{"localhost", &intermediate};
    ASSERT_TRUE(root.ok() && intermediate.ok() && leaf.ok()) << "could not generate the test chain";
    const chain_file chain{leaf, intermediate};
    ASSERT_TRUE(chain.ok()) << "could not write " << chain.path();

    qb::io::tcp::ssl::listener typed{qb::io::ssl::Context::server(chain.path(), leaf.key())};
    ASSERT_TRUE(typed.context().ok()) << typed.context().error();
    qb::io::tcp::ssl::listener raw;
    raw.init(qb::io::ssl::create_server_context(TLS_server_method(), chain.path(), leaf.key()));
    ASSERT_NE(raw.ssl_handle(), nullptr) << "create_server_context refused the chain file";
    for (auto *server : {&typed, &raw}) {
        ASSERT_EQ(server->listen_v4(0, "127.0.0.1"), 0);
        auto pair = verifying_pair(root);
        ASSERT_TRUE(open_tls_connection(*server, server->local_endpoint().port(), pair));
        EXPECT_TRUE(complete_tls_handshake(pair)) << (server == &typed ? "Context::server" : "create_server_context")
                                                  << ": the client could not reach the root through the server's chain";
    }

    qb::io::tcp::ssl::listener leaf_only{leaf.context()};
    ASSERT_EQ(leaf_only.listen_v4(0, "127.0.0.1"), 0);
    auto refused = verifying_pair(root);
    ASSERT_TRUE(open_tls_connection(leaf_only, leaf_only.local_endpoint().port(), refused));
    EXPECT_FALSE(complete_tls_handshake(refused)) << "a leaf without its intermediate was accepted: the verification was relaxed";
}

// The client side of the same rule (Huly QB-611): `configure_client_certificate` presents the client's whole
// chain, to a server that requires a client certificate and trusts only the root.
TEST(TlsPeerVerification, AClientPresentsTheWholeChainItsCertificateFileHolds) {
    const generated_identity root{"qb-mtls-root", nullptr, generated_identity::role::authority};
    const generated_identity intermediate{"qb-mtls-intermediate", &root, generated_identity::role::authority};
    const generated_identity server_leaf{"localhost", &root};
    const generated_identity client_leaf{"qb-mtls-client", &intermediate};
    ASSERT_TRUE(root.ok() && intermediate.ok() && server_leaf.ok() && client_leaf.ok()) << "could not generate the test chains";
    const chain_file client_chain{client_leaf, intermediate};
    ASSERT_TRUE(client_chain.ok()) << "could not write " << client_chain.path();

    qb::io::tcp::ssl::listener server{
        qb::io::ssl::Context::server(server_leaf.cert(), server_leaf.key()).trust(root.cert()).verify(qb::io::ssl::VerifyMode::peer_require)
    };
    ASSERT_TRUE(server.context().ok()) << server.context().error();
    ASSERT_EQ(server.listen_v4(0, "127.0.0.1"), 0);

    auto client_context = qb::io::ssl::Context::client().trust(root.cert());
    ASSERT_TRUE(qb::io::ssl::configure_client_certificate(client_context.native(), client_chain.path(), client_leaf.key()));
    tls_pair pair{qb::io::tcp::ssl::socket{client_context}};
    ASSERT_TRUE(open_tls_connection(server, server.local_endpoint().port(), pair));
    EXPECT_TRUE(complete_tls_handshake(pair)) << "the server could not reach the root through the client's chain";
}

// Who may connect to a server set up by `configure_mtls()` or by the free function, with the default mode and with
// `SSL_VERIFY_PEER` written, over TLS 1.2 and 1.3 (Huly QB-1384). By default a client without a certificate is refused, for
// that reason; with the mode written it is served. One that presents a certificate of the server's authority is served by
// both, and one of another authority by neither.
TEST(TlsPeerVerification, ConfigureMtlsRequiresAClientCertificateUnlessTheModeMakesItOptional) {
    using qb::io::ssl::Context;
    const generated_identity authority{"qb-clients-authority", nullptr, generated_identity::role::authority};
    const generated_identity other{"qb-another-authority", nullptr, generated_identity::role::authority};
    const generated_identity server_leaf{"localhost", &authority};
    const generated_identity known{"qb-known-client", &authority}, unknown{"qb-unknown-client", &other};
    ASSERT_TRUE(authority.ok() && other.ok() && server_leaf.ok() && known.ok() && unknown.ok()) << "could not generate the identities";

    const struct {
        const char *what;
        bool (*configure)(qb::io::tcp::ssl::listener &, const std::string &);
        bool required;
    } servers[] = {
        {"configure_mtls(ca)", [](auto &s, const std::string &ca) { return s.configure_mtls(ca); }, true},
        {"configure_mtls(ca, SSL_VERIFY_PEER)", [](auto &s, const std::string &ca) { return s.configure_mtls(ca, SSL_VERIFY_PEER); }, false},
        {"configure_mtls_server_context(ctx, ca)",
         [](auto &s, const std::string &ca) { return qb::io::ssl::configure_mtls_server_context(s.ssl_handle(), ca); }, true},
        {"configure_mtls_server_context(ctx, ca, SSL_VERIFY_PEER)",
         [](auto &s, const std::string &ca) { return qb::io::ssl::configure_mtls_server_context(s.ssl_handle(), ca, SSL_VERIFY_PEER); }, false},
    };
    const struct {
        const char               *what;
        const generated_identity *identity;
    } clients[] = {{"no certificate", nullptr}, {"its authority's certificate", &known}, {"another authority's", &unknown}};
    const struct {
        const char *what;
        int         version;
        int         no_certificate; // the alert the client is told
    } protocols[] = {
        {"TLS 1.2", TLS1_2_VERSION, SSL_R_SSLV3_ALERT_HANDSHAKE_FAILURE}, {"TLS 1.3", TLS1_3_VERSION, SSL_R_TLSV13_ALERT_CERTIFICATE_REQUIRED}
    };
    for (const auto &server : servers)
        for (const auto &client : clients)
            for (const auto &protocol : protocols) {
                SCOPED_TRACE(std::string(server.what) + ", " + client.what + ", " + protocol.what);
                qb::io::tcp::ssl::listener listener{server_leaf.context()};
                ASSERT_TRUE(server.configure(listener, authority.cert()));
                ASSERT_TRUE(listener.set_tls_protocol_versions(protocol.version, protocol.version));
                ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);

                auto context = Context::client().trust(authority.cert());
                if (client.identity)
                    context.identity(client.identity->cert(), client.identity->key());
                ASSERT_TRUE(context.ok()) << context.error();
                tls_pair pair{qb::io::tcp::ssl::socket{context}};
                ASSERT_TRUE(open_tls_connection(listener, listener.local_endpoint().port(), pair));

                const auto made = complete_tls_handshake(pair);
                if (client.identity == &known || (!client.identity && !server.required)) {
                    ASSERT_TRUE(made);
                    EXPECT_TRUE(tls_round_trip(pair, "ping", "pong"));
                    EXPECT_EQ(qb::io::ssl::get_certificate(pair.server.ssl_handle()).subject.find("qb-known-client") != std::string::npos,
                              client.identity != nullptr)
                        << "the server does not know whom it serves";
                    continue;
                }
                EXPECT_FALSE(made) << "the server took this client";
                if (made)
                    continue;
                EXPECT_EQ(refusal_told_to(pair.server).reason,
                          client.identity ? SSL_R_CERTIFICATE_VERIFY_FAILED : SSL_R_PEER_DID_NOT_RETURN_A_CERTIFICATE);
                // The client reads the server's alert, the rest of its own flight unread when it was refused (Huly QB-1414).
                const refusal told = refusal_told_to(pair.client);
                EXPECT_EQ(told.reason, client.identity ? SSL_R_TLSV1_ALERT_UNKNOWN_CA : protocol.no_certificate)
                    << "error " << told.system_error;
            }
}

// An `on_verify` hook of the listener's context still judges the client's certificate once `configure_mtls()`, or the free
// function, has set the mode, as after `Context::verify()` (Huly QB-1414).
TEST(TlsPeerVerification, ConfigureMtlsKeepsTheOnVerifyHookOfItsContext) {
    using qb::io::ssl::Context;
    using qb::io::ssl::VerifyContext;
    const generated_identity authority{"qb-clients-authority", nullptr, generated_identity::role::authority};
    const generated_identity server_leaf{"localhost", &authority}, known{"qb-known-client", &authority};
    ASSERT_TRUE(authority.ok() && server_leaf.ok() && known.ok()) << "could not generate the identities";
    const struct {
        const char *what;
        bool (*configure)(qb::io::tcp::ssl::listener &, const std::string &);
    } servers[] = {
        {"configure_mtls(ca)", [](auto &s, const std::string &ca) { return s.configure_mtls(ca); }},
        {"configure_mtls_server_context(ctx, ca)",
         [](auto &s, const std::string &ca) { return qb::io::ssl::configure_mtls_server_context(s.ssl_handle(), ca); }},
    };
    for (const auto &server : servers)
        for (const bool refuses : {false, true}) {
            SCOPED_TRACE(std::string(server.what) + (refuses ? ", a hook that refuses" : ", a hook that agrees"));
            int                        asked = 0;
            qb::io::tcp::ssl::listener listener{server_leaf.context().on_verify([&asked, refuses](bool preverified, VerifyContext &) {
                ++asked;
                return preverified && !refuses;
            })};
            ASSERT_TRUE(server.configure(listener, authority.cert()));
            ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
            tls_pair pair{qb::io::tcp::ssl::socket{Context::client().trust(authority.cert()).identity(known.cert(), known.key())}};
            ASSERT_TRUE(open_tls_connection(listener, listener.local_endpoint().port(), pair));
            EXPECT_EQ(complete_tls_handshake(pair), !refuses);
            EXPECT_GT(asked, 0) << "the hook was not asked about the client's certificate";
        }
}

// The client the TLS page gives for a program that trusts its own authority ALONE. Context::client().trust(file) adds the
// file to the system's authorities on every system; this one loads none of them. The system's are what SSL_CERT_FILE names
// here, the place OpenSSL reads its default authorities from on every platform: Context::client() accepts their server,
// which proves that the system knows them, and the client of the page refuses it for its authority, and accepts its own.
TEST(TlsPeerVerification, AClientOfItsOwnAuthorityAloneRefusesTheSystems) {
    using qb::io::ssl::Context;
    const generated_identity system{"qb-the-systems-authority", nullptr, generated_identity::role::authority};
    const generated_identity own{"qb-the-programs-authority", nullptr, generated_identity::role::authority};
    const generated_identity leaf_of_the_system{"localhost", &system}, leaf_of_its_own{"localhost", &own};
    ASSERT_TRUE(system.ok() && own.ok() && leaf_of_the_system.ok() && leaf_of_its_own.ok()) << "could not generate the authorities";
    const char *const kept = std::getenv("SSL_CERT_FILE");
    struct restore {
        bool        had;
        std::string value;
        ~restore() {
            assign_ssl_cert_file(had ? value.c_str() : nullptr);
        }
    } const put_back{kept != nullptr, kept ? kept : ""};
    assign_ssl_cert_file(system.cert().c_str());

    const auto both  = Context::client().trust(own.cert());
    const auto alone = Context::adopt(SSL_CTX_new(TLS_client_method()))
                           .min_version(qb::io::ssl::TlsVersion::v1_2)
                           .trust(own.cert())
                           .verify(qb::io::ssl::VerifyMode::peer);
    ASSERT_TRUE(both.ok() && alone.ok()) << both.error() << alone.error();
    const struct {
        const char               *what;
        const Context            &client;
        const generated_identity &server;
        bool                      accepted;
    } rows[] = {
        {"both, a server of the system's", both, leaf_of_the_system, true},
        {"both, a server of its own", both, leaf_of_its_own, true},
        {"alone, a server of the system's", alone, leaf_of_the_system, false},
        {"alone, a server of its own", alone, leaf_of_its_own, true},
    };
    for (const auto &row : rows) {
        SCOPED_TRACE(row.what);
        qb::io::tcp::ssl::listener server{row.server.context()};
        ASSERT_EQ(server.listen_v4(0, "127.0.0.1"), 0);
        tls_pair pair{qb::io::tcp::ssl::socket{row.client}};
        ASSERT_TRUE(open_tls_connection(server, server.local_endpoint().port(), pair));
        EXPECT_EQ(complete_tls_handshake(pair), row.accepted);
        EXPECT_EQ(SSL_get_verify_result(pair.client.ssl_handle()), row.accepted ? X509_V_OK : X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY);
    }
}

// A generated leaf names its host in its subjectAltName (Huly QB-1178): OpenSSL 4.1 no longer falls back to the CN, so a
// CN-only leaf failed both chain cases above there. Verified against its authority with the subject never consulted,
// so an OpenSSL that still falls back gives the same answer; the refused name must be refused for the name (the
// chain built), and the accepted one proves the signature and the dates.
TEST(TlsPeerVerification, AGeneratedLeafNamesItsHostInItsSubjectAltName) {
    using qb::io::test::name_check_error;
    using qb::io::test::name_check_text;
    using qb::io::test::name_kind;
    const generated_identity authority{"qb-san-authority", nullptr, generated_identity::role::authority};
    const generated_identity leaf{"localhost", &authority};
    ASSERT_TRUE(authority.ok());
    ASSERT_TRUE(leaf.ok());
    const int named = name_check_error(leaf.x509(), authority.x509(), "localhost", name_kind::host);
    EXPECT_EQ(named, X509_V_OK) << "localhost: " << name_check_text(named);
    const int other = name_check_error(leaf.x509(), authority.x509(), "wrong.example.com", name_kind::host);
    EXPECT_EQ(other, X509_V_ERR_HOSTNAME_MISMATCH) << "wrong.example.com: " << name_check_text(other);
    EXPECT_EQ(X509_get_ext_by_NID(authority.x509(), NID_subject_alt_name, -1), -1) << "an authority names no host";
}

// A connect under way -- the -1 of a non-blocking socket's connect(), to complete later -- is told the connect's own
// error, the would-block the plain connect answers, whatever the TLS setup it runs after left in the thread's error: a
// host with no default certificate file (SSL_CERT_FILE naming none) made SSL_CTX_set_default_verify_paths() leave ENOENT,
// and the caller read a failure (Huly QB-1284; 3.3.0 the same). Both forms that can be under way -- an endpoint, a list
// of endpoints --, with the host's store, without a default certificate file, and with verification off; the thread's
// error set before the call to nothing and to an unrelated error. A timed form waits for its connect: never under way.
TEST(TlsPeerVerification, AConnectUnderWayIsToldItsConnectsOwnErrorWhateverTheStoreLeft) {
    qb::io::tcp::listener server;
    ASSERT_EQ(server.listen(qb::io::endpoint().as_in("127.0.0.1", 0)), 0);
    const auto        port   = server.local_endpoint().port();
    const std::string absent = "./qb-no-such-certificate-store-" + std::to_string(port) + ".pem"; // named, never created
    const char *const kept   = std::getenv("SSL_CERT_FILE");
    const std::string keep   = kept ? kept : "";
    struct restore {
        bool        had;
        std::string value;
        ~restore() {
            assign_ssl_cert_file(had ? value.c_str() : nullptr);
        }
    } const put_back{kept != nullptr, keep};
    const struct {
        const char *what;
        bool        no_store;
        bool        verify;
    } rows[] = {
        {"the host's default store", false, true}, {"no default certificate file", true, true}, {"verification off: no store read", true, false}
    };
    for (auto const &row : rows)
        for (const bool list : {false, true})
            for (const int before : {0, static_cast<int>(ECONNRESET)}) { // Winsock's codes are long constants
                SCOPED_TRACE(std::string(row.what) + (list ? ", a list of endpoints" : ", an endpoint") + ", the thread's error "
                             + std::to_string(before) + " before");
                assign_ssl_cert_file(row.no_store ? absent.c_str() : kept ? keep.c_str() : nullptr);
                qb::io::tcp::socket twin; // the plain connect, to read what it answers here
                ASSERT_EQ(twin.init(AF_INET), 0);
                ASSERT_EQ(twin.set_nonblocking(true), 0);
                qb::io::socket::set_last_errno(before);
                const int                plain     = twin.connect(qb::io::endpoint().as_in("127.0.0.1", port));
                const int                plain_err = qb::io::socket::get_last_errno();
                qb::io::tcp::ssl::socket client;
                if (!row.verify)
                    client.set_insecure();
                ASSERT_EQ(static_cast<qb::io::tcp::socket &>(client).init(AF_INET), 0);
                ASSERT_EQ(client.set_nonblocking(true), 0);
                qb::io::socket::set_last_errno(before);
                const auto ep  = qb::io::endpoint().as_in("127.0.0.1", port);
                const int  r   = list ? client.connect(std::vector<qb::io::endpoint>{ep}, "localhost") : client.connect(ep, "localhost");
                const int  err = qb::io::socket::get_last_errno();
                std::printf("[ UNDERWAY ] %s%s, %d before: plain %d (error %d), TLS %d (error %d: %s)\n", row.what, list ? ", a list" : "",
                            before, plain, plain_err, r, err, std::strerror(err));
                ASSERT_TRUE(plain == -1 && qb::io::socket_no_error(plain_err))
                    << "the plain connect is not under way on this host (" << plain << ", error " << plain_err << "): the case proves nothing";
                EXPECT_EQ(r, -1);
                EXPECT_TRUE(qb::io::socket_no_error(err)) << "a connect under way was told " << err << " (" << std::strerror(err) << ")";
                EXPECT_EQ(err, plain_err);
            }
}
