/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/tls/tls-accept-queue.cpp
 * @brief The thread's OpenSSL error queue around the TLS calls paid once a connection, and a session OpenSSL could not
 *        set up (Huly QB-1284).
 *
 * A thread that accepts TLS connections shares its OpenSSL error queue with every TLS session it drives, and OpenSSL 3
 * reads that queue in `SSL_get_error()`: an entry left there turns a read that only had to wait into a failure.
 *   - an accepted connection leaves the queue as it found it -- nothing queued, nothing taken, the program's marks where
 *     they were; 3.3.0 left OpenSSL's "passed a null parameter" there for each one, and a thread that only accepts
 *     never emptied it;
 *   - a refused one too: the connection is aborted, its reason logged and gone with it; and the attach itself
 *     queues nothing, and leaves the queue alone when it refuses its arguments;
 *   - a census: no TLS call that succeeds -- the two set-ups, the handshake's steps, a write, a read, the certificate
 *     getters, the two ends -- leaves an entry;
 *   - an entry the program left in the queue, one that says what a refused state says included, makes no sound session
 *     read as refused, at the accept, at the client's set-up or at the attach; and an entry a served step of the call
 *     left, saying the same, hides no refused state and fails no served one;
 *   - a client's refused set-up leaves none of its entries, and `tls_failure()` tells the same reason whatever the
 *     program had left in the queue, each allocation refused in turn (Huly QB-1395);
 *   - a set-up served carries what the program set on its session: what is applied once, and a session of the
 *     program's own, are never made a second time;
 *   - `SSL_set_accept_state()` and `SSL_set_connect_state()` return nothing: with one of their allocations refused,
 *     OpenSSL leaves a session whose next use reads a null pointer inside libssl. Each allocation of an accept, and of a
 *     client's set-up and first step, is refused in turn: the call refuses the connection or goes on with a session
 *     that works, and the process lives.
 *
 * OpenSSL's allocator is replaced before OpenSSL allocates: this binary owns every allocation of its libcrypto.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup Tests
 */

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <openssl/bio.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/sslerr.h>

#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/ssl/context.h>
#include <qb/io/tcp/ssl/listener.h>
#include <qb/io/tcp/ssl/socket.h>

#include "../../shared/ssl_fixtures.h"

namespace tls_accept_queue_test {

using qb::io::ssl::Context;
using qb::io::test::require_ssl_files;
using qb::io::test::ssl_resource_path;

// OpenSSL's allocator: every allocation of libcrypto's and libssl's goes through here, and the one armed is refused.
long refuse_after    = -1; ///< the allocations still granted before one is refused; -1: none is refused
bool one_was_refused = false;
bool refusal_lasts   = false; ///< every allocation after the refused one is refused too, until refuse_after is set again
/// Where OpenSSL asked for the first block refused since one_was_refused was cleared: the file and line it gives its
/// allocator ("?" when it gives none).
const char *refused_in_file = "?";
int         refused_at_line = 0;

bool
granted(const char *const file, int const line) noexcept {
    if (refuse_after < 0)
        return true;
    if (refuse_after-- != 0)
        return true;
    if (!one_was_refused) {
        refused_in_file = file != nullptr ? file : "?";
        refused_at_line = line;
    }
    one_was_refused = true;
    if (refusal_lasts)
        refuse_after = 0; // the next one too
    return false;
}

// As OpenSSL's own allocator answers: nothing for 0 octets, which is no refusal and is not counted.
void *
openssl_malloc(std::size_t size, const char *file, int line) {
    return size != 0 && granted(file, line) ? std::malloc(size) : nullptr;
}

void *
openssl_realloc(void *block, std::size_t size, const char *file, int line) {
    if (size == 0) {
        std::free(block);
        return nullptr;
    }
    return granted(file, line) ? std::realloc(block, size) : nullptr;
}

void
openssl_free(void *block, const char *, int) {
    std::free(block);
}

/// 1 when OpenSSL took the allocator: asked before main(), before anything allocates through OpenSSL.
const int allocator_taken = CRYPTO_set_mem_functions(openssl_malloc, openssl_realloc, openssl_free);

/// While not 0, every SSL_new() of the process is served and leaves this entry in the thread's queue: what a step
/// served before the state call may leave there -- an allocation OpenSSL was refused and did without.
unsigned long a_served_step_leaves = 0;
int           served_steps_left    = 0; ///< How many times one left it.

/// An ex_data callback of the program's: OpenSSL calls it for each session it makes, inside SSL_new().
void
leave_an_entry(void *, void *, CRYPTO_EX_DATA *, int, long, void *) {
    if (a_served_step_leaves == 0)
        return;
    ++served_steps_left;
    ERR_raise(ERR_GET_LIB(a_served_step_leaves), ERR_GET_REASON(a_served_step_leaves));
}

/// Not negative when OpenSSL took the callback.
const int served_step_index = CRYPTO_get_ex_new_index(CRYPTO_EX_INDEX_SSL, 0, nullptr, leave_an_entry, nullptr, nullptr);

/// While not 0, every socket BIO OpenSSL makes is made and leaves this entry in the thread's queue: what a served
/// attach, which makes the session's socket BIO, may leave there. (A socket BIO alone: OpenSSL makes BIOs of other
/// kinds inside the calls around it.)
unsigned long a_served_attach_leaves = 0;

void
leave_an_entry_of_the_attach(void *bio, void *, CRYPTO_EX_DATA *, int, long, void *) {
    if (a_served_attach_leaves != 0 && BIO_method_type(static_cast<BIO *>(bio)) == BIO_TYPE_SOCKET)
        ERR_raise(ERR_GET_LIB(a_served_attach_leaves), ERR_GET_REASON(a_served_attach_leaves));
}

/// Not negative when OpenSSL took the callback.
const int served_attach_index = CRYPTO_get_ex_new_index(CRYPTO_EX_INDEX_BIO, 0, nullptr, leave_an_entry_of_the_attach, nullptr, nullptr);

/// The program's own entries, as it leaves them: one under its mark, one above.
void
plant_the_programs_entries() {
    ERR_clear_error();
    ERR_raise(ERR_LIB_USER, 41);
    ASSERT_EQ(ERR_set_mark(), 1);
    ERR_raise(ERR_LIB_USER, 42);
}

/// The queue is what plant_the_programs_entries() left, whole and in order, its mark where it was. Empties it.
void
expect_the_programs_entries(const char *after) {
    EXPECT_EQ(ERR_GET_REASON(ERR_peek_last_error()), 42) << after << ": the newest entry is not the program's";
    EXPECT_EQ(ERR_pop_to_mark(), 1) << after << ": the program's mark is gone";
    EXPECT_EQ(ERR_GET_REASON(ERR_get_error()), 41) << after << ": the program's first entry is gone";
    EXPECT_EQ(ERR_peek_error(), 0ul) << after << ": an entry more than the program's";
    ERR_clear_error();
}

std::string
openssl_text(unsigned long code) {
    char text[256];
    ERR_error_string_n(code, text, sizeof(text));
    return std::string(text);
}

/// A TLS listener on a loopback port, and where it listens.
struct listening {
    qb::io::tcp::ssl::listener listener;
    qb::io::endpoint           at;

    explicit listening(Context context)
        : listener(std::move(context)) {
        EXPECT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
        at = qb::io::endpoint("127.0.0.1", listener.local_endpoint().port());
    }
};

/// The accept of the form asked for: 0 and an open socket, or -1.
int
accept_by(qb::io::tcp::ssl::listener const &listener, bool const returned, qb::io::tcp::ssl::socket &accepted) {
    if (!returned)
        return listener.accept(accepted);
    accepted = listener.accept();
    return accepted.is_open() ? 0 : -1;
}

// An accepted connection queues nothing and takes nothing: from an empty queue it leaves it empty, and the program's
// entries and mark are where they were after it.
TEST(TlsAcceptQueue, AnAcceptedConnectionLeavesTheQueueAsItFoundIt) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");
    listening server(Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem")));
    for (const bool returned : {true, false}) {
        for (const bool planted : {false, true}) {
            SCOPED_TRACE(std::string(returned ? "accept()" : "accept(socket &)") + (planted ? ", entries planted" : ", an empty queue"));
            qb::io::tcp::socket peer;
            ASSERT_EQ(peer.connect(server.at), 0);
            if (planted) {
                ASSERT_NO_FATAL_FAILURE(plant_the_programs_entries());
            } else {
                ERR_clear_error();
            }
            qb::io::tcp::ssl::socket accepted;
            ASSERT_EQ(accept_by(server.listener, returned, accepted), 0);
            ASSERT_TRUE(accepted.is_open());
            if (planted) {
                expect_the_programs_entries("the accept");
            } else {
                EXPECT_EQ(ERR_peek_error(), 0ul) << "the accept left " << openssl_text(ERR_peek_error());
            }
            ERR_clear_error();
        }
    }
}

// attach_socket() itself, on a session with no BIO yet and on one already attached: served, and nothing queued. It
// asked such a session its descriptor, for which OpenSSL queues "passed a null parameter".
TEST(TlsAcceptQueue, AnAttachLeavesNothingInTheQueue) {
    qb::io::tcp::listener plain;
    ASSERT_EQ(plain.listen_v4(0, "127.0.0.1"), 0);
    qb::io::tcp::socket peer;
    ASSERT_EQ(peer.connect(qb::io::endpoint("127.0.0.1", plain.local_endpoint().port())), 0);
    SSL_CTX *const context = SSL_CTX_new(TLS_client_method());
    ASSERT_NE(context, nullptr);
    SSL *const session = SSL_new(context);
    ASSERT_NE(session, nullptr);
    ERR_clear_error();
    EXPECT_TRUE(qb::io::ssl::attach_socket(session, peer.native_handle()));
    EXPECT_EQ(ERR_peek_error(), 0ul) << "the first attach left " << openssl_text(ERR_peek_error());
    ERR_clear_error();
    EXPECT_TRUE(qb::io::ssl::attach_socket(session, peer.native_handle()));
    EXPECT_EQ(ERR_peek_error(), 0ul) << "the second attach left " << openssl_text(ERR_peek_error());
    EXPECT_EQ(SSL_get_fd(session), static_cast<int>(peer.native_handle()));
    ASSERT_NO_FATAL_FAILURE(plant_the_programs_entries());
    EXPECT_FALSE(qb::io::ssl::attach_socket(nullptr, peer.native_handle()));
    EXPECT_FALSE(qb::io::ssl::attach_socket(session, static_cast<::socket_type>(-1)));
    expect_the_programs_entries("an attach refused for its arguments");
    SSL_free(session);
    SSL_CTX_free(context);
}

// A session one of whose BIOs the program replaced is attached again by its next step, both ways. A step refused the new BIO
// tells it by the thread's error, and leaves the queue as the thread had it, whichever side was replaced.
TEST(TlsAcceptQueue, AStepRefusedItsAttachLeavesTheQueueAsItFoundIt) {
    ASSERT_EQ(allocator_taken, 1) << "OpenSSL refused the allocator: the case proves nothing";
    qb::io::tcp::listener plain;
    ASSERT_EQ(plain.listen_v4(0, "127.0.0.1"), 0);
    const qb::io::endpoint at("127.0.0.1", plain.local_endpoint().port());
    for (const bool reads : {true, false}) {
        for (const bool planted : {false, true}) {
            SCOPED_TRACE(std::string(reads ? "the read side replaced" : "the write side replaced")
                         + (planted ? ", entries planted" : ", an empty queue"));
            qb::io::tcp::ssl::socket client;
            client.set_insecure();
            const int connecting = client.n_connect(at, "localhost");
            ASSERT_TRUE(connecting == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno()));
            SSL *const session = client.ssl_handle();
            const auto until   = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            do { // its first message is sent: the step that follows has nothing to write
                ASSERT_EQ(client.handshake_status(), 0);
                ASSERT_LT(std::chrono::steady_clock::now(), until);
            } while (BIO_number_written(SSL_get_wbio(session)) == 0);
            const int fd = static_cast<int>(client.native_handle());
            ASSERT_EQ(std::make_pair(SSL_get_rfd(session), SSL_get_wfd(session)), std::make_pair(fd, fd));
            BIO *const others = BIO_new(BIO_s_mem());
            ASSERT_NE(others, nullptr);
            if (reads)
                SSL_set0_rbio(session, others);
            else
                SSL_set0_wbio(session, others);

            if (planted) {
                ASSERT_NO_FATAL_FAILURE(plant_the_programs_entries());
            } else {
                ERR_clear_error();
            }
            one_was_refused = false;
            refuse_after    = 0;
            const int step  = client.handshake_status();
            const int error = qb::io::socket::get_last_errno();
            refuse_after    = -1;
            EXPECT_TRUE(one_was_refused) << "nothing was attached: the case proves nothing";
            EXPECT_EQ(step, -1);
            EXPECT_EQ(error, qb::io::socket_error_no_memory);
            if (planted) {
                expect_the_programs_entries("the refused attach");
            } else {
                EXPECT_EQ(ERR_peek_error(), 0ul) << "the refused attach left " << openssl_text(ERR_peek_error());
            }
            ERR_clear_error();

            EXPECT_EQ(client.handshake_status(), 0) << "granted its BIO, the step goes on";
            EXPECT_EQ(std::make_pair(SSL_get_rfd(session), SSL_get_wfd(session)), std::make_pair(fd, fd));
        }
    }
}

// A listener given no context refuses the session of every connection it accepts: -1, ECONNABORTED, the connection
// closed -- and the queue as the acceptor's thread had it, the refusal's reason logged and gone.
TEST(TlsAcceptQueue, ARefusedSessionLeavesTheQueueAsItFoundIt) {
    listening server{Context{}};
    for (const bool returned : {true, false}) {
        for (const bool planted : {false, true}) {
            SCOPED_TRACE(std::string(returned ? "accept()" : "accept(socket &)") + (planted ? ", entries planted" : ", an empty queue"));
            qb::io::tcp::socket peer;
            ASSERT_EQ(peer.connect(server.at), 0);
            if (planted) {
                ASSERT_NO_FATAL_FAILURE(plant_the_programs_entries());
            } else {
                ERR_clear_error();
            }
            qb::io::tcp::ssl::socket accepted;
            EXPECT_EQ(accept_by(server.listener, returned, accepted), -1);
            EXPECT_FALSE(accepted.is_open());
            if (!returned) {
                EXPECT_EQ(qb::io::socket::get_last_errno(), ECONNABORTED);
            }
            if (planted) {
                expect_the_programs_entries("the refused accept");
            } else {
                EXPECT_EQ(ERR_peek_error(), 0ul) << "the refused accept left " << openssl_text(ERR_peek_error());
            }
            ERR_clear_error();
        }
    }
}

/// A client and the server's end of its connection, on one thread, neither blocking: set up, not yet shaken hands.
struct connection {
    qb::io::tcp::ssl::socket client, server;
};

/// Both handshakes stepped until each is complete (1) or one failed (-1): the last answers.
std::pair<int, int>
shake_hands(connection &both) {
    int        client = 0, server = 0;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while ((client == 0 || server == 0) && client >= 0 && server >= 0 && std::chrono::steady_clock::now() < until) {
        if (client == 0)
            client = both.client.handshake_status();
        if (server == 0)
            server = both.server.handshake_status();
    }
    return {client, server};
}

// The census of the TLS calls: none that succeeds leaves an entry in the thread's queue. Each is made from an empty
// queue; the handshake's steps, a read and a write empty the queue themselves before they call OpenSSL.
TEST(TlsAcceptQueue, NoTlsCallThatSucceedsLeavesAnEntry) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");
    const auto left = [](const char *call) {
        const unsigned long entry = ERR_peek_error();
        EXPECT_EQ(entry, 0ul) << call << " left " << openssl_text(entry);
        ERR_clear_error();
    };
    ERR_clear_error();
    Context for_server = Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"));
    ASSERT_TRUE(for_server.ok()) << for_server.error();
    left("Context::server()");
    Context for_client = Context::client().trust(ssl_resource_path("cert.pem")).verify(qb::io::ssl::VerifyMode::none);
    ASSERT_TRUE(for_client.ok()) << for_client.error();
    left("Context::client(), trust(), verify()");
    listening server(std::move(for_server));
    ASSERT_EQ(server.listener.set_nonblocking(true), 0);
    for (const bool with_a_context : {true, false}) {
        SCOPED_TRACE(with_a_context ? "a client built from a Context" : "a client with a context of its own");
        connection both;
        if (with_a_context)
            both.client = qb::io::tcp::ssl::socket(for_client);
        else
            both.client.set_insecure();
        ERR_clear_error();
        EXPECT_TRUE(both.client.set_sni_hostname("localhost"));
        left("set_sni_hostname()");
        const int connecting = both.client.n_connect(server.at, "localhost");
        ASSERT_TRUE(connecting == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno()));
        left("n_connect()");
        ASSERT_EQ(both.client.set_nonblocking(true), 0);
        int        accepted = -1;
        const auto until    = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while ((accepted = server.listener.accept(both.server)) != 0 && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        ASSERT_EQ(accepted, 0);
        left("accept(socket &)");
        ASSERT_EQ(both.server.set_nonblocking(true), 0);
        ASSERT_EQ(shake_hands(both), std::make_pair(1, 1));
        left("the handshake's steps");
        ASSERT_EQ(both.client.write("ping", 4), 4);
        left("write()");
        char text[16];
        int  got = 0;
        for (int i = 0; i < 20000 && got == 0; ++i)
            got = both.server.read(text, sizeof(text));
        ASSERT_EQ(got, 4);
        left("read()");
        static_cast<void>(both.client.get_peer_certificate_details());
        static_cast<void>(both.client.get_peer_certificate_chain());
        static_cast<void>(both.client.tls_server_end_point());
        left("the certificate getters");
        static_cast<void>(both.client.disconnect());
        left("the client's disconnect()");
        static_cast<void>(both.server.disconnect());
        left("the server's disconnect()");
    }
}

/// The code OpenSSL queues when SSL_set_accept_state() (`server`) or SSL_set_connect_state() is refused an allocation:
/// read from a refusal provoked here, on a session of OpenSSL's own. An OpenSSL whose two calls allocate nothing (3.0)
/// refuses no state: a code of its TLS library's stands for it, and an old entry that holds it fails no session either.
/// 0 when none could be provoked.
unsigned long
the_code_of_a_refused_state(bool const server) {
    SSL_CTX *const context = SSL_CTX_new(server ? TLS_server_method() : TLS_client_method());
    unsigned long  code    = 0;
    for (long n = 0; context != nullptr && n < 64 && code == 0; ++n) {
        SSL *const session = SSL_new(context);
        if (session == nullptr)
            break;
        ERR_clear_error();
        one_was_refused = false;
        refuse_after    = n;
        if (server)
            SSL_set_accept_state(session);
        else
            SSL_set_connect_state(session);
        refuse_after = -1;
        code         = ERR_peek_last_error();
        SSL_free(session);
        if (!one_was_refused) {
            if (n == 0)
                code = ERR_PACK(ERR_LIB_SSL, 0, ERR_R_INTERNAL_ERROR);
            break;
        }
    }
    ERR_clear_error();
    SSL_CTX_free(context);
    return code;
}

// A session's state is judged by the queue at two doors, the accept and the client's set-up; the attach judges by what
// SSL_set_fd() answers. Can an entry the program left before the call make a sound session read as refused? At each
// door: the queue holding one old entry, then two, the newer saying what a refused state says -- the same library, the
// same reason --, and the call is served, the session it made shakes hands. The accept reads above a mark of its own,
// set on the newest entry when the call begins: what is under it is not read, whatever it says, and stays. The client's
// set-up does the same: the program's entries and its mark are read back after it.
TEST(TlsAcceptQueue, AnOldEntryOfTheProgramFailsNoSoundSession) {
    ASSERT_EQ(allocator_taken, 1) << "OpenSSL refused the allocator: the case proves nothing";
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");
    const unsigned long refused_accept = the_code_of_a_refused_state(true), refused_connect = the_code_of_a_refused_state(false);
    ASSERT_NE(refused_accept, 0ul) << "no refusal of the server state could be provoked: the case proves nothing";
    ASSERT_NE(refused_connect, 0ul) << "no refusal of the client state could be provoked: the case proves nothing";
    std::cout << "[  STATE   ] a refused server state queues " << openssl_text(refused_accept) << ", a refused client state "
              << openssl_text(refused_connect) << '\n';
    // What the program left: its own entry under its mark; then, for two, an entry that says what a refused state says.
    const auto plant = [](int const entries, unsigned long const refusal) {
        ERR_clear_error();
        ERR_raise(ERR_LIB_USER, 41);
        ASSERT_EQ(ERR_set_mark(), 1);
        if (entries == 2)
            ERR_raise(ERR_GET_LIB(refusal), ERR_GET_REASON(refusal));
    };
    const auto as_planted = [](int const entries, unsigned long const refusal, const char *after) {
        if (entries == 2) {
            EXPECT_EQ(ERR_peek_last_error(), refusal) << after << ": the newest entry is not the one planted";
        }
        EXPECT_EQ(ERR_pop_to_mark(), 1) << after << ": the program's mark is gone";
        EXPECT_EQ(ERR_GET_REASON(ERR_get_error()), 41) << after << ": the program's entry is gone";
        EXPECT_EQ(ERR_peek_error(), 0ul) << after << ": an entry more than the program's";
        ERR_clear_error();
    };
    listening server(Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem")));
    ASSERT_EQ(server.listener.set_nonblocking(true), 0);
    const auto accept_into = [&server](qb::io::tcp::ssl::socket &accepted) {
        int        answer = -1;
        const auto until  = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while ((answer = server.listener.accept(accepted)) != 0 && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return answer;
    };
    for (const int entries : {1, 2}) {
        SCOPED_TRACE(entries == 1 ? "one old entry" : "two old entries, the newer saying what a refused state says");
        {
            SCOPED_TRACE("the accept");
            connection both;
            both.client.set_insecure();
            const int connecting = both.client.n_connect(server.at, "localhost");
            ASSERT_TRUE(connecting == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno()));
            ASSERT_EQ(both.client.set_nonblocking(true), 0);
            ASSERT_NO_FATAL_FAILURE(plant(entries, refused_accept));
            ASSERT_EQ(accept_into(both.server), 0) << "the accept refused a sound session";
            as_planted(entries, refused_accept, "the accept");
            ASSERT_EQ(both.server.set_nonblocking(true), 0);
            EXPECT_EQ(shake_hands(both), std::make_pair(1, 1)) << "the session accepted does not shake hands";
        }
        {
            SCOPED_TRACE("the client's set-up");
            connection both;
            both.client.set_insecure();
            ASSERT_NO_FATAL_FAILURE(plant(entries, refused_connect));
            const int connecting = both.client.n_connect(server.at, "localhost");
            ASSERT_TRUE(connecting == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno())) << "the set-up refused a sound session";
            EXPECT_FALSE(both.client.tls_failure()) << both.client.tls_failure().message();
            as_planted(entries, refused_connect, "the client's set-up");
            ASSERT_EQ(both.client.set_nonblocking(true), 0);
            ASSERT_EQ(accept_into(both.server), 0);
            ASSERT_EQ(both.server.set_nonblocking(true), 0);
            EXPECT_EQ(shake_hands(both), std::make_pair(1, 1)) << "the session set up does not shake hands";
        }
        {
            SCOPED_TRACE("the attach");
            qb::io::tcp::listener plain;
            ASSERT_EQ(plain.listen_v4(0, "127.0.0.1"), 0);
            qb::io::tcp::socket peer;
            ASSERT_EQ(peer.connect(qb::io::endpoint("127.0.0.1", plain.local_endpoint().port())), 0);
            SSL_CTX *const context = SSL_CTX_new(TLS_client_method());
            ASSERT_NE(context, nullptr);
            SSL *const session = SSL_new(context);
            ASSERT_NE(session, nullptr);
            ASSERT_NO_FATAL_FAILURE(plant(entries, refused_accept));
            EXPECT_TRUE(qb::io::ssl::attach_socket(session, peer.native_handle())) << "the attach refused a sound session";
            EXPECT_EQ(SSL_get_fd(session), static_cast<int>(peer.native_handle()));
            as_planted(entries, refused_accept, "the attach");
            SSL_free(session);
            SSL_CTX_free(context);
        }
    }
}

/// What a sweep refuses, and over what queue.
struct sweep {
    unsigned long left    = 0;     ///< not 0: every SSL_new() of the call is served and leaves this entry in the queue
    bool          planted = true;  ///< the program's entries are in the queue; false: it is empty, the path with no mark
    bool          lasting = false; ///< every allocation from the refused one on is refused; false: that one alone
};

std::string
said(sweep const how) {
    return std::string(how.planted ? "over the program's entries" : "over an empty queue")
           + (how.lasting ? ", every allocation from the refused one on" : ", one allocation alone")
           + (how.left != 0 ? ", a served step's entry in the queue" : "");
}

/// Each allocation of an accept refused in turn: the accept refuses the connection (-1, ECONNABORTED) or returns a
/// session whose first step waits, the queue is as the thread had it, and the process lives. Over an empty queue an
/// accept whose first attempt met something in the queue is made again: one allocation refused alone is recovered
/// there, and a refusal that lasts aborts.
void
accept_through_every_refused_allocation(sweep const how) {
    ASSERT_EQ(allocator_taken, 1) << "OpenSSL refused the allocator: the case proves nothing";
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");
    listening server(Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem")));
    for (const bool returned : {true, false}) {
        SCOPED_TRACE(std::string(returned ? "accept(), " : "accept(socket &), ") + said(how));
        long places = 0, aborted = 0;
        for (long n = 0;; ++n) {
            qb::io::tcp::socket peer;
            ASSERT_EQ(peer.connect(server.at), 0);
            if (how.planted) {
                ASSERT_NO_FATAL_FAILURE(plant_the_programs_entries());
            } else {
                ERR_clear_error();
            }
            qb::io::tcp::ssl::socket accepted;
            one_was_refused      = false;
            a_served_step_leaves = how.left;
            refusal_lasts        = how.lasting;
            refuse_after         = n;
            const int answer     = accept_by(server.listener, returned, accepted);
            refuse_after         = -1;
            refusal_lasts        = false;
            a_served_step_leaves = 0;
            if (how.planted) {
                expect_the_programs_entries("the accept");
            } else {
                EXPECT_EQ(ERR_peek_error(), 0ul) << "allocation " << n << ": the accept left " << openssl_text(ERR_peek_error());
                ERR_clear_error();
            }
            if (!one_was_refused) {
                ASSERT_EQ(answer, 0) << "the accept failed with every allocation granted";
                break; // every allocation of an accept was refused once
            }
            ++places;
            if (answer != 0) {
                ++aborted;
                EXPECT_FALSE(accepted.is_open());
                continue;
            }
            // A session OpenSSL built with an allocation refused on the way: it is used -- a step of its handshake, with
            // nothing to read yet, waits.
            ASSERT_EQ(accepted.set_nonblocking(true), 0);
            EXPECT_EQ(accepted.handshake_status(), 0) << "allocation " << n;
            ERR_clear_error();
            ASSERT_LT(n, 100000) << "the sweep does not end";
        }
        std::cout << "[  ALLOC   ] " << (returned ? "accept(), " : "accept(socket &), ") << said(how) << ": " << places
                  << " allocations refused in turn, " << aborted << " accepts aborted\n";
        EXPECT_GT(places, 0) << "no allocation of OpenSSL's was met: the case proves nothing";
        if (how.planted || how.lasting) {
            EXPECT_GT(aborted, 0) << "no refused allocation aborted an accept: the case proves nothing";
        }
    }
}

// SSL_set_accept_state() returns nothing. With one of its allocations refused, OpenSSL queues an error and leaves a
// session without its record method, whose next use -- the attach that follows -- reads a null pointer inside libssl.
// Each allocation of an accept is refused in turn: the accept refuses the connection (-1, ECONNABORTED) or returns a
// session that shakes hands, the queue is as the thread had it, and the process lives.
TEST(TlsAcceptQueue, AnAcceptLivesThroughEveryAllocationOpenSslIsRefused) {
    for (const bool planted : {true, false})
        for (const bool lasting : {false, true})
            ASSERT_NO_FATAL_FAILURE(accept_through_every_refused_allocation({0, planted, lasting}));
}

/// Each allocation of a client's set-up and of the first step of its handshake refused in turn: the connect refuses,
/// or the step fails or waits, and the process lives. The queue is read after the set-up, before the step, which
/// empties it as every step does: served or refused, it is as the thread had it, the refused set-up's reason told by
/// its socket alone. Nothing is asked of the listener but to be drained: a set-up that is refused shuts its
/// connection down before the listener had it, and a system may then hand none over (macOS).
void
set_up_through_every_refused_allocation(sweep const how) {
    ASSERT_EQ(allocator_taken, 1) << "OpenSSL refused the allocator: the case proves nothing";
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");
    qb::io::tcp::listener plain;
    ASSERT_EQ(plain.listen_v4(0, "127.0.0.1"), 0);
    ASSERT_EQ(plain.set_nonblocking(true), 0);
    const qb::io::endpoint at("127.0.0.1", plain.local_endpoint().port());
    const Context          context = Context::client().trust(ssl_resource_path("cert.pem"));
    ASSERT_TRUE(context.ok()) << context.error();
    SCOPED_TRACE("a client's set-up, " + said(how));
    long places = 0, refused_set_ups = 0, refused_attaches = 0;
    for (long n = 0;; ++n) {
        qb::io::tcp::ssl::socket client(context);
        if (how.planted) {
            ASSERT_NO_FATAL_FAILURE(plant_the_programs_entries());
        } else {
            ERR_clear_error();
        }
        one_was_refused       = false;
        a_served_step_leaves  = how.left;
        refusal_lasts         = how.lasting;
        refuse_after          = n;
        const int  connecting = client.n_connect(at, "localhost");
        const int  error      = qb::io::socket::get_last_errno();
        const bool set_up     = connecting == 0 || qb::io::socket_no_error(error);
        const long armed      = refuse_after; // the queue is read with every allocation granted
        refuse_after          = -1;
        if (!set_up) {
            EXPECT_TRUE(client.tls_failure()) << "allocation " << n << ": the refused set-up tells no reason";
        }
        if (how.planted) {
            expect_the_programs_entries(set_up ? "a served set-up" : "a refused set-up");
        } else {
            EXPECT_EQ(ERR_peek_error(), 0ul) << "allocation " << n << (set_up ? ": the served" : ": the refused") << " set-up left "
                                             << openssl_text(ERR_peek_error());
            ERR_clear_error();
        }
        refuse_after = armed;
        int step     = -2;
        if (set_up)
            step = client.handshake_status();
        const int step_error       = qb::io::socket::get_last_errno();
        refuse_after               = -1;
        refusal_lasts              = false;
        a_served_step_leaves       = 0;
        const unsigned long unread = ERR_peek_last_error();
        client.disconnect();
        qb::io::tcp::socket peer;
        while (plain.accept(peer) == 0)
            peer.disconnect();
        if (!one_was_refused) {
            EXPECT_EQ(step, 0) << "the first step of a handshake nobody answers waits";
            break;
        }
        ++places;
        if (step == -2) {
            ++refused_set_ups;
        } else {
            EXPECT_TRUE(step == 0 || step == -1) << "allocation " << n << ": the step answered " << step;
            if (step == -1 && step_error == qb::io::socket_error_no_memory) { // the attach, told by the thread's error
                ++refused_attaches;
                EXPECT_EQ(unread, 0ul) << "allocation " << n << ": the refused attach left " << openssl_text(unread);
            }
        }
        ERR_clear_error();
        ASSERT_LT(n, 100000) << "the sweep does not end";
    }
    std::cout << "[  ALLOC   ] a client's set-up and first step, " << said(how) << ": " << places << " allocations refused in turn, "
              << refused_set_ups << " set-ups refused, " << refused_attaches << " attaches\n";
    EXPECT_GT(places, 0) << "no allocation of OpenSSL's was met: the case proves nothing";
    EXPECT_GT(refused_set_ups, 0) << "no refused allocation refused a set-up: the case proves nothing";
    EXPECT_GT(refused_attaches, 0) << "no refused allocation refused an attach: the case proves nothing";
}

// The client's side: SSL_set_connect_state() returns nothing either. Each allocation of a client's set-up and of the
// first step of its handshake is refused in turn: the connect refuses, or the step fails or waits, and the process
// lives.
TEST(TlsAcceptQueue, AClientSetUpLivesThroughEveryAllocationOpenSslIsRefused) {
    for (const bool planted : {true, false})
        for (const bool lasting : {false, true})
            ASSERT_NO_FATAL_FAILURE(set_up_through_every_refused_allocation({0, planted, lasting}));
}

/// A client's set-up with its allocation `n` refused: what it answered, and where the allocation was.
struct answered {
    bool            met     = false; ///< an allocation was refused
    bool            refused = false;
    bool            session = false; ///< the session was made: a later step refused the set-up
    int             left    = 0;     ///< the entries a served step left: `served_steps_left` of the set-up
    std::error_code why;
    std::string     said;  ///< get_last_ssl_error_string(), the queue emptied first
    std::string     where; ///< OpenSSL's file and line, by which two runs are known to have refused the same allocation; empty: `met` is false
};

answered
a_set_up_refused_at(long const n, Context const &context, unsigned long const left, bool const planted, bool const lasting) {
    answered                 told;
    qb::io::tcp::ssl::socket client(context);
    ERR_clear_error();
    if (planted) {
        plant_the_programs_entries();
        ERR_raise(ERR_LIB_SSL, SSL_R_WRONG_VERSION_NUMBER); // as a failed TLS call leaves one: a reason that could be taken for this one's
    }
    one_was_refused      = false;
    served_steps_left    = 0;
    a_served_step_leaves = left;
    refusal_lasts        = lasting;
    refuse_after         = n;
    told.refused         = client.init_client("localhost") != 0;
    refuse_after         = -1;
    refusal_lasts        = false;
    a_served_step_leaves = 0;
    told.met             = one_was_refused;
    told.session         = client.ssl_handle() != nullptr;
    told.left            = served_steps_left;
    if (told.met)
        told.where = std::string(refused_in_file) + ":" + std::to_string(refused_at_line);
    told.why = client.tls_failure();
    ERR_clear_error();
    told.said = client.get_last_ssl_error_string();
    return told;
}

// A refused set-up tells why the call that failed was refused, whatever the program left in the queue: `tls_failure()`
// was the SSL library's first entry over an empty queue and the newest entry of any library over the program's, and an
// allocation refused inside SSL_new() or SSL_set_connect_state() was then told as another reason (Huly QB-1395). Each
// allocation of a set-up is refused in turn, that one alone and every one from it on, over an empty queue and over the
// program's entries; with a served step's entry in the queue too, which is no reason of the refused call's. What the
// queue no longer holds, get_last_ssl_error_string() still says, as it did in 3.3.0.
TEST(TlsAcceptQueue, ARefusedSetUpTellsTheSameReasonWhateverTheQueueHeld) {
    ASSERT_EQ(allocator_taken, 1) << "OpenSSL refused the allocator: the case proves nothing";
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");
    const Context context = Context::client().trust(ssl_resource_path("cert.pem"));
    ASSERT_TRUE(context.ok()) << context.error();
    const unsigned long served = ERR_PACK(ERR_LIB_SSL, 0, SSL_R_UNSUPPORTED_PROTOCOL);
    for (const bool lasting : {false, true}) {
        long places = 0, refused = 0, after_it = 0, differ = 0;
        for (long n = 0;; ++n) {
            const answered alone = a_set_up_refused_at(n, context, 0, false, lasting);
            if (!alone.met)
                break;
            ++places;
            const answered over = a_set_up_refused_at(n, context, 0, true, lasting);
            const answered left = a_set_up_refused_at(n, context, served, false, lasting);
            ASSERT_TRUE(over.met) << "allocation " << n << ", " << alone.where << ": not reached over the program's entries";
            ASSERT_EQ(alone.where, over.where) << "allocation " << n << ": not the same allocation, the case proves nothing";
            EXPECT_EQ(alone.refused, over.refused) << "allocation " << n << ", " << alone.where;
            EXPECT_EQ(alone.why, over.why) << "allocation " << n << ", " << alone.where << ": \"" << alone.why.message()
                                           << "\" over an empty queue, \"" << over.why.message() << "\" over the program's entries";
            differ += alone.why != over.why;
            if (left.refused && left.session) { // SSL_new() was served, and left its entry
                EXPECT_GT(left.left, 0) << "allocation " << n << ", " << left.where << ": the served step left no entry";
                after_it += left.left != 0;
                EXPECT_NE(static_cast<unsigned long>(static_cast<unsigned int>(left.why.value())), served)
                    << "allocation " << n << ", " << left.where << ": the entry a served step left is told for the refusal's reason";
            }
            if (!alone.refused)
                continue;
            ++refused;
            EXPECT_TRUE(alone.why) << "allocation " << n << ", " << alone.where;
            for (const answered *each : {&alone, &over}) {
                const std::string reason = !each->session ? "No SSL handle"
                                           : each->why.category() == qb::io::ssl::openssl_category()
                                               ? openssl_text(static_cast<unsigned int>(each->why.value()))
                                               : "No SSL error in queue";
                EXPECT_EQ(each->said, reason) << "allocation " << n << ", " << alone.where;
            }
            ASSERT_LT(n, 100000) << "the sweep does not end";
        }
        std::cout << "[  ALLOC   ] a client's set-up, " << (lasting ? "every allocation from the refused one on" : "one allocation alone")
                  << ": " << places << " refused in turn, " << refused << " set-ups refused, " << differ
                  << " told otherwise over the program's entries\n";
        EXPECT_GT(refused, 0) << "no refused allocation refused a set-up: the case proves nothing";
        EXPECT_GT(after_it, 0) << "no set-up was refused past its session: the served step's entry proves nothing";
    }
}

// A step served before the state call may leave an entry in the queue, and that entry may say what a refused state
// says -- the same library, the same reason. A refusal must not hide behind it (a state judged by the newest code,
// read before the call and after, takes the two for one entry, and the session is used: a null pointer read inside
// libssl), and a served state must not be taken for refused because of it. An ex_data callback of the test's makes
// every SSL_new() leave such an entry, the session made all the same. A served accept and a served set-up: the session
// shakes hands, and the accept leaves the queue as it found it. Then each allocation of an accept, and of a client's
// set-up and first step, refused in turn with that entry there: the same answers as without it, and the process lives.
TEST(TlsAcceptQueue, AnEntryAServedStepLeftHidesNoRefusedStateAndFailsNoServedOne) {
    ASSERT_EQ(allocator_taken, 1) << "OpenSSL refused the allocator: the case proves nothing";
    ASSERT_GE(served_step_index, 0) << "OpenSSL refused the callback: the case proves nothing";
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");
    const unsigned long refused_accept = the_code_of_a_refused_state(true), refused_connect = the_code_of_a_refused_state(false);
    ASSERT_NE(refused_accept, 0ul) << "no refusal of the server state could be provoked: the case proves nothing";
    ASSERT_NE(refused_connect, 0ul) << "no refusal of the client state could be provoked: the case proves nothing";
    {
        // the callback does leave the entry, and SSL_new() is served
        SSL_CTX *const context = SSL_CTX_new(TLS_client_method());
        ASSERT_NE(context, nullptr);
        ERR_clear_error();
        a_served_step_leaves = refused_connect;
        SSL *const session   = SSL_new(context);
        a_served_step_leaves = 0;
        EXPECT_NE(session, nullptr);
        EXPECT_EQ(ERR_peek_last_error(), refused_connect) << "SSL_new() did not leave the entry: the case proves nothing";
        ERR_clear_error();
        SSL_free(session);
        SSL_CTX_free(context);
    }
    {
        SCOPED_TRACE("a served set-up, a served accept");
        listening server(Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem")));
        ASSERT_EQ(server.listener.set_nonblocking(true), 0);
        connection both;
        both.client.set_insecure();
        ERR_clear_error();
        a_served_step_leaves = refused_connect;
        const int connecting = both.client.n_connect(server.at, "localhost");
        const int error      = qb::io::socket::get_last_errno();
        a_served_step_leaves = 0;
        ASSERT_TRUE(connecting == 0 || qb::io::socket_no_error(error)) << "the set-up took a served step's entry for a refused state";
        EXPECT_FALSE(both.client.tls_failure()) << both.client.tls_failure().message();
        EXPECT_EQ(ERR_peek_error(), 0ul) << "the set-up left what its served step queued: " << openssl_text(ERR_peek_error());
        ASSERT_EQ(both.client.set_nonblocking(true), 0);
        ERR_clear_error();
        int        answer    = -1;
        const auto until     = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        a_served_step_leaves = refused_accept;
        while ((answer = server.listener.accept(both.server)) != 0 && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        a_served_step_leaves = 0;
        ASSERT_EQ(answer, 0) << "the accept took a served step's entry for a refused state";
        EXPECT_EQ(ERR_peek_error(), 0ul) << "the accept left what its served step queued: " << openssl_text(ERR_peek_error());
        ERR_clear_error();
        ASSERT_EQ(both.server.set_nonblocking(true), 0);
        EXPECT_EQ(shake_hands(both), std::make_pair(1, 1)) << "the sessions do not shake hands";
    }
    {
        // The attach is the accept's last step: served, it may leave an entry too. The accept is served, and the queue
        // is as it was found.
        SCOPED_TRACE("a served attach that leaves an entry");
        ASSERT_GE(served_attach_index, 0) << "OpenSSL refused the callback: the case proves nothing";
        listening server(Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem")));
        for (const bool planted : {false, true}) {
            qb::io::tcp::socket peer;
            ASSERT_EQ(peer.connect(server.at), 0);
            if (planted) {
                ASSERT_NO_FATAL_FAILURE(plant_the_programs_entries());
            } else {
                ERR_clear_error();
            }
            qb::io::tcp::ssl::socket accepted;
            a_served_attach_leaves = refused_accept;
            const int answer       = server.listener.accept(accepted);
            a_served_attach_leaves = 0;
            EXPECT_EQ(answer, 0) << "the accept took a served attach's entry for a refusal";
            if (planted) {
                expect_the_programs_entries("an accept whose attach left an entry");
            } else {
                EXPECT_EQ(ERR_peek_error(), 0ul) << "the accept left what its served attach queued: " << openssl_text(ERR_peek_error());
                ERR_clear_error();
            }
        }
    }
    for (const bool planted : {true, false}) {
        ASSERT_NO_FATAL_FAILURE(accept_through_every_refused_allocation({refused_accept, planted, false}));
        ASSERT_NO_FATAL_FAILURE(set_up_through_every_refused_allocation({refused_connect, planted, false}));
    }
}

/// A verify callback of the program's own: OpenSSL's verdict, unchanged.
int
the_programs_verify_callback(int const verified, X509_STORE_CTX *) {
    return verified;
}

// A set-up whose first attempt is in doubt is made again on another session, and that is done only where a second
// session loses nothing. What is applied once and forgotten -- resumption forbidden, a session to resume, OCSP asked
// for -- and a session that is the program's own -- one it gave through init(), one the socket already had and the
// program configured -- are not made again: such a set-up is judged where nothing is done twice. One whose last
// connection left a renegotiation unfinished is OpenSSL's to refuse from then on: another takes all it carried. Each of
// the six, first with a step served that leaves an entry (the session the set-up makes), then with each allocation of the
// set-up refused in turn (a refused state among them): the set-up is refused, or it is served and the SESSION ITSELF
// carries what the program set -- its options, its session, its status type, its verify callback and the program's
// own datum. A set-up served on a second session answered 0 and connected without them. A socket whose set-up was
// refused makes no step, and set up again with every allocation granted it carries the same.
TEST(TlsAcceptQueue, ASetUpServedCarriesWhatTheProgramSetOnItsSession) {
    ASSERT_EQ(allocator_taken, 1) << "OpenSSL refused the allocator: the case proves nothing";
    ASSERT_GE(served_step_index, 0) << "OpenSSL refused the callback: the case proves nothing";
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");
    const unsigned long refused_connect = the_code_of_a_refused_state(false);
    ASSERT_NE(refused_connect, 0ul) << "no refusal of the client state could be provoked: the case proves nothing";
    // A TLS session to resume, from a handshake.
    qb::io::ssl::Session saved;
    {
        listening server(Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem")));
        ASSERT_EQ(server.listener.set_nonblocking(true), 0);
        connection both;
        both.client.set_insecure();
        const int connecting = both.client.n_connect(server.at, "localhost");
        ASSERT_TRUE(connecting == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno()));
        ASSERT_EQ(both.client.set_nonblocking(true), 0);
        int        answer = -1;
        const auto until  = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while ((answer = server.listener.accept(both.server)) != 0 && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        ASSERT_EQ(answer, 0);
        ASSERT_EQ(both.server.set_nonblocking(true), 0);
        ASSERT_EQ(shake_hands(both), std::make_pair(1, 1));
        saved = both.client.get_session();
        ASSERT_TRUE(saved.is_valid());
        ERR_clear_error();
    }
    qb::io::tcp::listener plain;
    ASSERT_EQ(plain.listen_v4(0, "127.0.0.1"), 0);
    ASSERT_EQ(plain.set_nonblocking(true), 0);
    const qb::io::endpoint at("127.0.0.1", plain.local_endpoint().port());
    const Context          context = Context::client().trust(ssl_resource_path("cert.pem"));
    ASSERT_TRUE(context.ok()) << context.error();
    static int the_programs_datum = 0;
    // The session is the program's own: it carries the program's datum, and a verify callback -- the program's, or, when
    // OpenSSL was refused the name to check, the one that refuses every certificate (the set-up fails closed there).
    const auto its_own = [](SSL *const session) {
        return session != nullptr && SSL_get_app_data(session) == &the_programs_datum && SSL_get_verify_callback(session) != nullptr;
    };
    struct row {
        const char                                     *name;
        std::function<void(qb::io::tcp::ssl::socket &)> set;    ///< what the program does before it connects
        std::function<bool(qb::io::tcp::ssl::socket &)> kept;   ///< the session carries it
        bool                                            minted; ///< the set-up makes the session
    };
    const row rows[] = {
        {"resumption forbidden", [](qb::io::tcp::ssl::socket &c) { ASSERT_TRUE(c.disable_session_resumption()); },
         [](qb::io::tcp::ssl::socket &c) { return (SSL_get_options(c.ssl_handle()) & SSL_OP_NO_TICKET) != 0; }, true},
        {"a session to resume", [&](qb::io::tcp::ssl::socket &c) { ASSERT_TRUE(c.set_session(saved)); },
         [&](qb::io::tcp::ssl::socket &c) { return SSL_get_session(c.ssl_handle()) == saved._session_handle; }, true},
        {"OCSP asked for", [](qb::io::tcp::ssl::socket &c) { ASSERT_TRUE(c.request_ocsp_stapling(true)); },
         [](qb::io::tcp::ssl::socket &c) { return SSL_get_tlsext_status_type(c.ssl_handle()) == TLSEXT_STATUSTYPE_ocsp; }, true},
        {"init() given a session of the program's own",
         [&](qb::io::tcp::ssl::socket &c) {
             SSL *const own = SSL_new(context.native());
             ASSERT_NE(own, nullptr);
             SSL_set_app_data(own, &the_programs_datum);
             SSL_set_verify(own, SSL_VERIFY_PEER, &the_programs_verify_callback);
             c.init(own);
         },
         [&](qb::io::tcp::ssl::socket &c) { return its_own(c.ssl_handle()); }, false},
        {"a socket that already has its session, which the program configured",
         [&](qb::io::tcp::ssl::socket &c) {
             ASSERT_EQ(c.init_client("localhost"), 0);
             SSL_set_app_data(c.ssl_handle(), &the_programs_datum);
             SSL_set_verify(c.ssl_handle(), SSL_VERIFY_PEER, &the_programs_verify_callback);
         },
         [&](qb::io::tcp::ssl::socket &c) { return its_own(c.ssl_handle()); }, false},
        {"a socket whose last connection left a renegotiation unfinished, its session configured by the program",
         [&](qb::io::tcp::ssl::socket &c) {
             ASSERT_TRUE(c.set_session(saved));
             ASSERT_TRUE(c.request_ocsp_stapling(true));
             ASSERT_EQ(c.init_client("localhost"), 0);
             SSL_set_app_data(c.ssl_handle(), &the_programs_datum);
             SSL_set_verify(c.ssl_handle(), SSL_VERIFY_PEER, &the_programs_verify_callback);
             SSL_set_options(c.ssl_handle(), SSL_OP_NO_TICKET);
             ASSERT_EQ(SSL_renegotiate(c.ssl_handle()), 1); // asked for, and never begun
             ASSERT_EQ(SSL_renegotiate_pending(c.ssl_handle()), 1) << "the case proves nothing";
         },
         [&](qb::io::tcp::ssl::socket &c) {
             SSL *const session = c.ssl_handle();
             return its_own(session) && SSL_renegotiate_pending(session) == 0 && SSL_get_session(session) == saved._session_handle
                    && (SSL_get_options(session) & SSL_OP_NO_TICKET) != 0 && SSL_get_tlsext_status_type(session) == TLSEXT_STATUSTYPE_ocsp;
         },
         false},
    };
    const auto drain = [&plain] {
        qb::io::tcp::socket peer;
        while (plain.accept(peer) == 0)
            peer.disconnect();
    };
    for (auto const &r : rows) {
        SCOPED_TRACE(r.name);
        if (r.minted) {
            // A step served that leaves an entry: SSL_new(), inside the set-up.
            qb::io::tcp::ssl::socket client(context);
            ASSERT_NO_FATAL_FAILURE(r.set(client));
            ERR_clear_error();
            a_served_step_leaves = refused_connect;
            const int connecting = client.n_connect(at, "localhost");
            const int error      = qb::io::socket::get_last_errno();
            a_served_step_leaves = 0;
            ASSERT_TRUE(connecting == 0 || qb::io::socket_no_error(error)) << "the set-up took a served step's entry for a refused state";
            EXPECT_TRUE(r.kept(client)) << "a step served left an entry: the set-up is served on a session without what the program set";
            ERR_clear_error();
            client.disconnect();
            drain();
        }
        long places = 0, served = 0, refused = 0;
        for (long n = 0;; ++n) {
            qb::io::tcp::ssl::socket client(context);
            ASSERT_NO_FATAL_FAILURE(r.set(client));
            ERR_clear_error();
            one_was_refused      = false;
            refuse_after         = n;
            const int connecting = client.n_connect(at, "localhost");
            const int error      = qb::io::socket::get_last_errno();
            refuse_after         = -1;
            const bool set_up    = connecting == 0 || qb::io::socket_no_error(error);
            if (set_up) {
                ++served;
                EXPECT_TRUE(r.kept(client)) << "allocation " << n << ": the set-up is served on a session without what the program set";
            } else {
                ++refused;
                char byte = 0;
                EXPECT_EQ(client.handshake_status(), -1) << "allocation " << n;
                EXPECT_EQ(client.connected(), -1) << "allocation " << n;
                EXPECT_EQ(client.read(&byte, 1), -1) << "allocation " << n;
                EXPECT_EQ(qb::io::socket::get_last_errno(), ENOTCONN) << "allocation " << n;
                EXPECT_EQ(client.write(&byte, 1), -1) << "allocation " << n;
                EXPECT_EQ(qb::io::socket::get_last_errno(), ENOTCONN) << "allocation " << n;
                client.close();
                const int again = client.n_connect(at, "localhost");
                EXPECT_TRUE(again == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno()))
                    << "allocation " << n << ": the set-up made again is refused with every allocation granted";
                EXPECT_TRUE(r.kept(client)) << "allocation " << n << ": the set-up made again is served without what the program set";
                EXPECT_EQ(client.handshake_status(), 0) << "allocation " << n << ": the first step of a handshake nobody answers waits";
            }
            ERR_clear_error();
            client.disconnect();
            drain();
            if (!one_was_refused) {
                EXPECT_TRUE(set_up) << "the set-up failed with every allocation granted";
                if (!r.minted) {
                    EXPECT_EQ(SSL_get_verify_callback(client.ssl_handle()), &the_programs_verify_callback)
                        << "with every allocation granted the program's own callback is the session's";
                }
                break; // every allocation of the set-up was refused once
            }
            ++places;
            ASSERT_LT(n, 100000) << "the sweep does not end";
        }
        std::cout << "[  ALLOC   ] a set-up, " << r.name << ": " << places << " allocations refused in turn, " << refused
                  << " set-ups refused, " << served << " served\n";
        EXPECT_GT(places, 0) << "no allocation of OpenSSL's was met: the case proves nothing";
        EXPECT_GT(refused, 0) << "no refused allocation refused a set-up: the state's refusal was not reached";
    }
    qb::io::ssl::free_session(saved);
}

/// How many allocations SSL_CTX_new() makes, with every one granted -- counted on a second context: the first one a
/// process makes also pays for what OpenSSL sets up once.
long
allocations_of_ssl_ctx_new(bool const server) {
    const SSL_METHOD *const method = server ? TLS_server_method() : TLS_client_method();
    SSL_CTX_free(SSL_CTX_new(method));
    refuse_after           = 1000000;
    SSL_CTX *const counted = SSL_CTX_new(method);
    const long     made    = 1000000 - refuse_after;
    refuse_after           = -1;
    SSL_CTX_free(counted);
    ERR_clear_error();
    return counted != nullptr ? made : 0;
}

// Context::client() and Context::server() make an SSL_CTX first, and OpenSSL may refuse it. The context is then empty,
// and it says why: error() names the call and OpenSSL's reason, and the thread's queue is as it was found -- an empty
// context with no error left OpenSSL's entry there, as in 3.3.0. Each allocation SSL_CTX_new() makes is refused in
// turn, over the program's entries: the context is empty and says why, or OpenSSL made it all the same. (Past
// SSL_CTX_new() the factories go on with their settings, whose loaders empty the queue themselves: nothing is asked of
// the queue there, and the sweep stops where SSL_CTX_new()'s own allocations end.)
TEST(TlsAcceptQueue, AContextOpenSslRefusesToMakeSaysWhyAndLeavesTheQueueAsItFoundIt) {
    ASSERT_EQ(allocator_taken, 1) << "OpenSSL refused the allocator: the case proves nothing";
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");
    for (const bool server : {false, true}) {
        SCOPED_TRACE(server ? "Context::server()" : "Context::client()");
        // How many allocations SSL_CTX_new() makes, with every one granted.
        const long of_the_call = allocations_of_ssl_ctx_new(server);
        ASSERT_GT(of_the_call, 0);
        long places = 0, refused = 0, with_a_reason = 0;
        for (long n = 0; n < of_the_call; ++n) {
            // What OpenSSL says of this refusal: the same allocation refused to SSL_CTX_new() itself, over an empty queue.
            ERR_clear_error();
            refuse_after               = n;
            SSL_CTX *const raw         = SSL_CTX_new(server ? TLS_server_method() : TLS_client_method());
            refuse_after               = -1;
            const unsigned long told   = raw == nullptr ? ERR_peek_last_error() : 0;
            const char *const   reason = told != 0 ? ERR_reason_error_string(told) : nullptr;
            SSL_CTX_free(raw);
            ASSERT_NO_FATAL_FAILURE(plant_the_programs_entries());
            one_was_refused       = false;
            refuse_after          = n;
            const Context context = server ? Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem")) : Context::client();
            refuse_after          = -1;
            ASSERT_TRUE(one_was_refused) << "allocation " << n << " of SSL_CTX_new()'s " << of_the_call << " was not reached";
            ++places;
            if (context.native() != nullptr) {
                ERR_clear_error();
                continue; // OpenSSL made the SSL_CTX without the block it was refused
            }
            ++refused;
            EXPECT_FALSE(context.ok());
            // error() names the call, then OpenSSL's reason for this very refusal where it gave one.
            EXPECT_EQ(context.error(), std::string("SSL_CTX_new failed") + (reason != nullptr ? std::string(": ") + reason : std::string()))
                << "allocation " << n;
            with_a_reason += reason != nullptr ? 1 : 0;
            expect_the_programs_entries("a context OpenSSL refused to make");
        }
        std::cout << "[  ALLOC   ] " << (server ? "Context::server()" : "Context::client()") << ": the " << places
                  << " allocations of SSL_CTX_new() refused in turn, " << refused << " of them an empty context that says why\n";
        EXPECT_GT(refused, 0) << "no refused allocation refused SSL_CTX_new(): the case proves nothing";
        EXPECT_GT(with_a_reason, 0) << "OpenSSL gave a reason for no refusal: the reason in error() is held by nothing";
        std::cout << "[  ALLOC   ] " << with_a_reason << " of those " << refused << " with OpenSSL's reason in error()\n";
    }
}

// The state that carries a context's role -- server or client -- is attached right after SSL_CTX_new(), and OpenSSL may
// refuse to attach it. A server's context came out ok() without it, and the first setting that needed a state made one
// with the client's role: alpn() offered the server's protocols as a client does, and the server selected none. Each
// allocation of Context::server() past SSL_CTX_new()'s own is refused in turn: the context says why and is not ok(), or
// it is ok(), takes alpn(), and a handshake selects the protocol the client offers. The client's factory the same, for
// the allocations that follow its SSL_CTX_new() (its role is the one a state has by default).
TEST(TlsAcceptQueue, AContextMadeWithAnAllocationRefusedKeepsItsRoleOrSaysWhy) {
    ASSERT_EQ(allocator_taken, 1) << "OpenSSL refused the allocator: the case proves nothing";
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");
    const std::vector<std::string> protocols{"qb-test"};
    for (const bool server : {true, false}) {
        SCOPED_TRACE(server ? "Context::server()" : "Context::client()");
        const long of_the_call = allocations_of_ssl_ctx_new(server);
        ASSERT_GT(of_the_call, 0);
        Context untouched = server ? Context::client() : Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"));
        untouched.alpn(protocols);
        ASSERT_TRUE(untouched.ok()) << untouched.error();
        long places = 0, refused = 0, shaken = 0, failed = 0;
        // The server's factory to its end; the client's for the allocations right after SSL_CTX_new(), where its state
        // is attached (it loads the system's authorities after that, at every call).
        for (long n = of_the_call; server || n < of_the_call + 32; ++n) {
            ERR_clear_error();
            one_was_refused = false;
            refuse_after    = n;
            Context made    = server ? Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem")) : Context::client();
            refuse_after    = -1;
            if (!one_was_refused)
                break; // every allocation of the factory was refused once
            const std::string where = std::string(refused_in_file) + ":" + std::to_string(refused_at_line);
            ++places;
            if (!made.ok()) {
                ++refused;
                EXPECT_FALSE(made.error().empty()) << "allocation " << n << ": a context that is not ok() and does not say why";
                continue;
            }
            made.alpn(protocols);
            ASSERT_TRUE(made.ok()) << "allocation " << n << ": " << made.error();
            listening listener(server ? made : untouched);
            ASSERT_EQ(listener.listener.set_nonblocking(true), 0);
            connection both;
            both.client = server ? qb::io::tcp::ssl::socket(untouched) : qb::io::tcp::ssl::socket(made);
            both.client.set_insecure();
            const int connecting = both.client.n_connect(listener.at, "localhost");
            ASSERT_TRUE(connecting == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno())) << "allocation " << n;
            ASSERT_EQ(both.client.set_nonblocking(true), 0);
            int        answer = -1;
            const auto until  = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while ((answer = listener.listener.accept(both.server)) != 0 && std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            ASSERT_EQ(answer, 0) << "allocation " << n;
            ASSERT_EQ(both.server.set_nonblocking(true), 0);
            // A context OpenSSL made without a block it was refused may be one whose handshake fails: an ordinary failed
            // connection, and no wrong role. A handshake that completes selected the protocol.
            if (shake_hands(both) != std::make_pair(1, 1)) {
                ++failed;
                std::cout << "[  ALLOC   ] allocation " << n << ", refused at " << where
                          << ": the context is ok() and its handshake fails -- the server: " << both.server.tls_failure().message() << '\n';
                ERR_clear_error();
                continue;
            }
            ++shaken;
            EXPECT_EQ(both.server.get_alpn_selected_protocol(), "qb-test")
                << "allocation " << n << ": the " << (server ? "server made with it refused selected" : "server selected") << " no protocol";
            EXPECT_EQ(both.client.get_alpn_selected_protocol(), "qb-test") << "allocation " << n;
            ASSERT_LT(n, 100000) << "the sweep does not end";
        }
        std::cout << "[  ALLOC   ] " << (server ? "Context::server()" : "Context::client()") << ", past SSL_CTX_new(): " << places
                  << " allocations refused in turn, " << refused << " contexts that say why, " << shaken << " that select the protocol, "
                  << failed << " whose handshake fails\n";
        EXPECT_GT(places, 0) << "no allocation past SSL_CTX_new() was met: the case proves nothing";
        EXPECT_GT(shaken, 0) << "no context made with an allocation refused shook hands: the case proves nothing";
        if (server) {
            EXPECT_GT(refused, 0) << "no refused allocation refused the context: the case proves nothing";
        }
    }
}

} // namespace tls_accept_queue_test
