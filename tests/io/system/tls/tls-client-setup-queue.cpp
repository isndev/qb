/**
 * @file system/tls/tls-client-setup-queue.cpp
 * @brief A TLS client's set-up leaves the thread's OpenSSL error queue as it found it (Huly QB-1284).
 *
 * A program may hold entries of its own in its thread's OpenSSL error queue when it sets a TLS client up, under marks
 * of its own. The set-up keeps them, served or refused: 3.3.0 did, and emptied the queue at the connection's first
 * handshake step only. Each door of a set-up -- `n_connect_v4()` on a session of a `Context`, on a session of the
 * socket's own context with `set_insecure()`, `init_client()` -- is called over one entry, over one entry under a mark
 * and over a full ring, served and refused:
 *   - served, the queue is read back as it was planted, the mark where it was;
 *   - refused by OpenSSL (a server name past its bound), the program's entries and its mark are read back under the
 *     entries the refusing call left for the program to read;
 *   - refused by qb (a `Context` that is not ok), OpenSSL queued nothing and the queue is as it was planted.
 * One door loses them, in 3.3.0 as now: a socket that makes its own verifying context loads the system's authorities,
 * and OpenSSL's loader empties the queue itself.
 *
 * The file calls nothing 3.3.0 does not have: its cases are run on 3.3.0 too.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup Tests
 */

#include <functional>
#include <iostream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <openssl/err.h>

#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>
#include <qb/io/tcp/ssl/context.h>
#include <qb/io/tcp/ssl/socket.h>

namespace tls_client_setup_queue_test {

using qb::io::ssl::Context;
using client = qb::io::tcp::ssl::socket;

/// What the program left in its thread's queue before the call.
enum class left { one_entry, one_entry_under_a_mark, a_full_ring };

const char *
said(left const what) {
    return what == left::one_entry ? "one entry" : what == left::one_entry_under_a_mark ? "one entry under a mark" : "a full ring";
}

/// The reasons of the program's entries, oldest first, as the queue holds them after plant(): sixteen raised fill the
/// ring, which keeps the newest fifteen.
std::vector<int>
planted(left const what) {
    if (what != left::a_full_ring)
        return {101};
    std::vector<int> reasons;
    for (int reason = 102; reason <= 116; ++reason)
        reasons.push_back(reason);
    return reasons;
}

void
plant(left const what) {
    ERR_clear_error();
    if (what != left::a_full_ring) {
        ERR_raise(ERR_LIB_USER, 101);
        if (what == left::one_entry_under_a_mark) {
            ASSERT_EQ(ERR_set_mark(), 1);
        }
        return;
    }
    for (int reason = 101; reason <= 116; ++reason)
        ERR_raise(ERR_LIB_USER, reason);
}

/// The queue after the call, read back and emptied.
struct after {
    std::vector<int> programs;        ///< the reasons of the program's entries, oldest first
    int              above    = 0;    ///< the entries of OpenSSL's own that stood above them
    bool             in_order = true; ///< no entry of the program's stood above one of OpenSSL's
    bool             mark     = true; ///< the program's mark was where it had set it (one entry under a mark)
};

after
read_back(left const what) {
    after queue;
    if (what == left::one_entry_under_a_mark) {
        // The program's mark is on its entry: popping to it tells whether it was there, and takes off what stood above.
        const unsigned long newest = ERR_peek_last_error();
        if (newest != 0 && ERR_GET_LIB(newest) != ERR_LIB_USER)
            queue.above = 1; // one at least
        queue.mark = ERR_pop_to_mark() == 1;
    }
    bool openssls_seen = false;
    for (unsigned long code = ERR_get_error(); code != 0; code = ERR_get_error()) {
        if (ERR_GET_LIB(code) == ERR_LIB_USER) {
            queue.programs.push_back(ERR_GET_REASON(code));
            queue.in_order = queue.in_order && !openssls_seen;
        } else {
            openssls_seen = true;
            ++queue.above;
        }
    }
    return queue;
}

std::string
shown(after const &queue) {
    std::string text = std::to_string(queue.programs.size()) + " of the program's";
    if (!queue.programs.empty())
        text += " (" + std::to_string(queue.programs.front()) + " to " + std::to_string(queue.programs.back()) + ")";
    return text + ", " + std::to_string(queue.above) + " of OpenSSL's above";
}

/// A door of the set-up: what it is called on, and whether it was served.
struct door {
    const char                   *name;
    std::function<bool(client &)> served;  ///< the call; true when the set-up was served
    bool                          context; ///< the session is a Context's (else the socket's own, set_insecure())
    bool                          tells;   ///< its answer tells a refused set-up from a served one in 3.3.0 too
};

/// A connect that is in progress was set up: only a refused set-up answers an error that is none of a connect's own.
/// (3.3.0 left the connect's own error in place when it refused the set-up after it: there the answer of a
/// non-blocking connect does not tell the refusal, and the refusing call's entry in the queue does.)
bool
set_up(int const answer) {
    return answer == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno());
}

class TlsClientSetupQueue : public ::testing::Test {
protected:
    void
    SetUp() override {
        ASSERT_EQ(plain.listen_v4(0, "127.0.0.1"), 0);
        ASSERT_EQ(plain.set_nonblocking(true), 0); // drained after each call; a refused set-up may have brought none
        port = plain.local_endpoint().port();
    }
    void
    TearDown() override {
        ERR_clear_error();
    }
    void
    drain() {
        qb::io::tcp::socket peer;
        while (plain.accept(peer) == 0)
            peer.disconnect();
    }
    std::vector<door>
    doors(std::string const &name) {
        const auto at = port;
        return {
            {"n_connect_v4(), a Context's session", [at](client &c) { return set_up(c.n_connect_v4("127.0.0.1", at)); }, true, false},
            {"n_connect(), a Context's session, the server's name given",
             [at, name = name](client &c) {
                 return set_up(c.n_connect(qb::io::endpoint("127.0.0.1", at), name.empty() ? std::string("localhost") : name));
             },
             true, false},
            {"n_connect(), the socket's own context, set_insecure()",
             [at, name = name](client &c) {
                 return set_up(c.n_connect(qb::io::endpoint("127.0.0.1", at), name.empty() ? std::string("localhost") : name));
             },
             false, false},
            {"init_client(), a Context's session",
             [name = name](client &c) { return c.init_client(name.empty() ? std::string("localhost") : name) == 0; }, true, true},
        };
    }

    qb::io::tcp::listener plain;
    unsigned short        port = 0;
};

// Served: the queue is read back as the program left it.
TEST_F(TlsClientSetupQueue, AServedSetUpLeavesTheProgramsEntriesAndItsMark) {
    const Context context = Context::client(); // made before anything is planted: OpenSSL's store loader empties the queue
    ASSERT_TRUE(context.ok()) << context.error();
    for (auto const &d : doors(std::string())) {
        for (const left what : {left::one_entry, left::one_entry_under_a_mark, left::a_full_ring}) {
            SCOPED_TRACE(std::string(d.name) + ", over " + said(what));
            client c = d.context ? client(context) : client();
            if (!d.context)
                c.set_insecure();
            ASSERT_NO_FATAL_FAILURE(plant(what));
            const bool  served = d.served(c);
            const after queue  = read_back(what);
            std::cout << "[  QUEUE   ] " << d.name << ", over " << said(what) << ": served " << served << "; " << shown(queue) << '\n';
            EXPECT_TRUE(served);
            EXPECT_EQ(queue.above, 0) << "the served set-up left an entry";
            EXPECT_TRUE(queue.mark) << "the program's mark is gone";
            if (what == left::a_full_ring && !d.context) {
                // The socket makes a context of its own: OpenSSL queues and takes back an entry while it makes one, and a
                // full ring drops its oldest for each. What the ring kept is read back in order.
                const std::vector<int> all = planted(what);
                ASSERT_GE(queue.programs.size(), all.size() - 2);
                EXPECT_EQ(queue.programs, std::vector<int>(all.end() - static_cast<std::ptrdiff_t>(queue.programs.size()), all.end()));
            } else {
                EXPECT_EQ(queue.programs, planted(what)) << "the program's entries were taken";
            }
            c.close();
            drain();
        }
    }
}

// Refused by OpenSSL -- a server name of 300 octets, past its bound: the program's entries and its mark are read back,
// under what the refusing call left for the program to read.
TEST_F(TlsClientSetupQueue, ASetUpOpenSslRefusesLeavesTheProgramsEntriesUnderItsOwn) {
    const Context context = Context::client();
    ASSERT_TRUE(context.ok()) << context.error();
    const std::vector<door> all = doors(std::string(300, 'a'));
    for (std::size_t i = 1; i < all.size(); ++i) { // the first door gives no name
        auto const &d = all[i];
        for (const left what : {left::one_entry, left::one_entry_under_a_mark, left::a_full_ring}) {
            SCOPED_TRACE(std::string(d.name) + ", a server name of 300 octets, over " + said(what));
            client c = d.context ? client(context) : client();
            if (!d.context)
                c.set_insecure();
            ASSERT_NO_FATAL_FAILURE(plant(what));
            const bool  served = d.served(c);
            const after queue  = read_back(what);
            std::cout << "[  QUEUE   ] " << d.name << ", a server name of 300 octets, over " << said(what) << ": served " << served << "; "
                      << shown(queue) << '\n';
            if (d.tells) {
                EXPECT_FALSE(served);
            }
            EXPECT_GE(queue.above, 1) << "the refusing call's entries are not there for the program to read";
            EXPECT_TRUE(queue.in_order) << "an entry of the program's stood above the refusing call's";
            EXPECT_TRUE(queue.mark) << "the program's mark is gone";
            // A full ring drops its oldest entry for each one OpenSSL queues: what it kept is read back in order.
            const std::vector<int> whole = planted(what);
            ASSERT_LE(queue.programs.size(), whole.size());
            ASSERT_GE(queue.programs.size() + 3, whole.size()) << "the program's entries were taken";
            if (what != left::a_full_ring) {
                EXPECT_EQ(queue.programs, whole) << "the program's entries were taken";
            }
            EXPECT_EQ(queue.programs, std::vector<int>(whole.end() - static_cast<std::ptrdiff_t>(queue.programs.size()), whole.end()));
            c.close();
            drain();
        }
    }
}

// Refused by qb -- a Context one of whose settings was refused is not used: OpenSSL is asked nothing, and the queue is
// as the program left it.
TEST_F(TlsClientSetupQueue, ASetUpRefusedOnAContextThatIsNotOkLeavesTheQueueAsItWas) {
    Context context = Context::client();
    context.ciphers("no-such-cipher");
    ASSERT_FALSE(context.ok());
    for (const left what : {left::one_entry, left::one_entry_under_a_mark, left::a_full_ring}) {
        SCOPED_TRACE(std::string("init_client(), a Context that is not ok, over ") + said(what));
        client c(context);
        ASSERT_NO_FATAL_FAILURE(plant(what));
        const int   answer = c.init_client("localhost");
        const after queue  = read_back(what);
        std::cout << "[  QUEUE   ] init_client(), a Context that is not ok, over " << said(what) << ": answer " << answer << "; "
                  << shown(queue) << '\n';
        EXPECT_NE(answer, 0);
        EXPECT_EQ(queue.above, 0);
        EXPECT_TRUE(queue.mark) << "the program's mark is gone";
        EXPECT_EQ(queue.programs, planted(what)) << "the program's entries were taken";
    }
}

// A socket that makes its own context and verifies with it loads the system's authorities at its set-up, and OpenSSL's
// loader empties the thread's queue itself, as it does for Context::client(): the program's entries do not come back,
// in 3.3.0 as now. A program that keeps entries of its own gives the socket a Context.
TEST_F(TlsClientSetupQueue, ASocketThatLoadsTheSystemsAuthoritiesLosesTheQueueInOpenSsl) {
    for (const left what : {left::one_entry, left::one_entry_under_a_mark, left::a_full_ring}) {
        SCOPED_TRACE(std::string("init_client(), the socket's own verifying context, over ") + said(what));
        client c;
        ASSERT_NO_FATAL_FAILURE(plant(what));
        EXPECT_EQ(c.init_client("localhost"), 0);
        std::cout << "[  QUEUE   ] init_client(), the socket's own verifying context, over " << said(what)
                  << ": the queue's oldest entry after " << ERR_peek_error() << '\n';
        EXPECT_EQ(ERR_peek_error(), 0ul) << "OpenSSL's loader no longer empties the queue: the case and the texts are to be read again";
        ERR_clear_error();
    }
}

} // namespace tls_client_setup_queue_test
