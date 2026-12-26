/**
 * @file system/tcp/socket-refused-allocation.cpp
 * @brief A socket call there is no memory for answers it: an error, or `std::bad_alloc` (Huly QB-1284).
 *
 * Each call below is made with each of its allocations refused in turn, from the first, until a run reaches none -- the
 * control, whose answer is the call's ordinary one:
 *   - a call by a name -- `bind()`, `listen()`, `connect()`, `n_connect()` of a URI, `connect_in()`, `n_connect_in()`, over
 *     TCP, UDP and TLS -- answers -1 with the system error of an allocation refused, and the socket serves the next call;
 *   - a setting of a TLS client -- its server name, its protocols -- answers false and the one before stays; a client whose
 *     server name cannot be kept is refused, never set up without it;
 *   - what a TLS session is asked for -- its peer's certificate, the chain, the end point, the protocol -- is thrown out,
 *     `std::bad_alloc`, never answered empty: an empty answer says that the peer has none;
 *   - a datagram there is no room for the largest of is read through the stack; one there is no memory to keep is dropped,
 *     counted, and the next is read; a datagram published there is no memory to queue queues nothing.
 *
 * Alone in its binary: it replaces the global allocation functions.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup Tests
 */

#include <atomic>
#include <chrono>
#include <cstddef>
#include <new>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/async/coroutine/offload.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>
#include <qb/io/transport/udp.h>
#include <qb/io/udp/socket.h>
#ifdef QB_HAS_SSL
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <qb/io/tcp/ssl/context.h>
#include <qb/io/tcp/ssl/listener.h>
#include <qb/io/tcp/ssl/socket.h>
#include "../../shared/ssl_fixtures.h"
#endif

#include "../../shared/loopback_fixture.h"
#include "../../shared/unix_socket_path.h"
#include "qb_test_global_allocation.h"

static_assert(qb::test::global_allocation::replaced, "this binary is registered where a program can replace the global allocation functions");

namespace socket_refused_allocation_test {

/// What the calling thread is refused: its `nth` allocation from now (-1: none), and any of `from` octets at least.
struct refusal {
    int         nth     = -1;
    std::size_t from    = static_cast<std::size_t>(-1);
    int         refused = 0;
};
thread_local refusal armed;

} // namespace socket_refused_allocation_test

bool
qb::test::global_allocation::admit(std::size_t const size) noexcept {
    auto &now = socket_refused_allocation_test::armed;
    if (size < now.from && (now.nth < 0 || now.nth-- != 0))
        return true;
    ++now.refused;
    return false;
}

namespace socket_refused_allocation_test {

using namespace std::chrono_literals;

/// No call here makes more allocations than this: a sweep that reaches it has lost its control.
constexpr int max_allocations = 256;

/// Runs @p call with its `nth` allocation refused; how many were, 0 or 1.
template <typename Call>
int
with_a_refusal(int const nth, Call &&call) {
    armed = refusal{nth};
    try {
        call();
    } catch (...) {
        const int refused = armed.refused;
        armed             = refusal{};
        if (refused == 0)
            throw;
        throw std::bad_alloc();
    }
    const int refused = armed.refused;
    armed             = refusal{};
    return refused;
}

/// Makes @p call -- on a socket of its own -- with each of its allocations refused in turn: -1 and the system error of an
/// allocation refused each time, then its ordinary answer.
template <typename Call>
void
a_refused_name_answers_no_memory(char const *const door, Call const &call) {
    SCOPED_TRACE(door);
    int refusals = 0;
    for (int nth = 0;; ++nth) {
        ASSERT_LT(nth, max_allocations) << "the control was never reached";
        int answer = 0, error = 0;
        qb::io::socket::set_last_errno(0);
        const int refused = with_a_refusal(nth, [&] {
            answer = call();
            error  = qb::io::socket::get_last_errno();
        });
        if (refused == 0) {
            EXPECT_EQ(answer, 0) << "the control, error " << error;
            break;
        }
        ++refusals;
        EXPECT_EQ(answer, -1) << "allocation " << nth << " refused";
        EXPECT_EQ(error, qb::io::socket_error_no_memory) << "allocation " << nth << " refused";
    }
    EXPECT_GE(refusals, 1) << "the premise: the call asks for memory";
}

TEST(SocketRefusedAllocation, ACallByANameAnswersThatThereIsNoMemory) {
    // Longer than a small string of any standard library
    const qb::io::test::unix_socket_path bound("bound-by-a-name"), served("served-by-a-name");
    const qb::io::uri                    at(bound.uri()), to(served.uri());

    a_refused_name_answers_no_memory("tcp::socket::bind(uri)", [&] {
        qb::io::tcp::socket socket;
        const int           answer = socket.bind(at);
        const int           error  = qb::io::socket::get_last_errno();
        socket.close();
        armed.nth = -1; // the call is over: what the case does next is not refused
        bound.remove();
        qb::io::socket::set_last_errno(error);
        return answer;
    });
    a_refused_name_answers_no_memory("tcp::listener::listen(uri)", [&] {
        qb::io::tcp::listener listener;
        const int             answer = listener.listen(at);
        const int             error  = qb::io::socket::get_last_errno();
        listener.close();
        armed.nth = -1;
        bound.remove();
        qb::io::socket::set_last_errno(error);
        return answer;
    });

    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen(to), 0);
    const auto taken = [&](int const answer) {
        const int error = qb::io::socket::get_last_errno();
        armed.nth       = -1;
        if (answer == 0) {
            qb::io::tcp::socket peer;
            EXPECT_EQ(listener.accept(peer), 0);
        }
        qb::io::socket::set_last_errno(error);
        return answer;
    };
    a_refused_name_answers_no_memory("tcp::socket::connect(uri)", [&] {
        qb::io::tcp::socket socket;
        return taken(socket.connect(to));
    });
    a_refused_name_answers_no_memory("tcp::socket::connect(uri, timeout)", [&] {
        qb::io::tcp::socket socket;
        return taken(socket.connect(to, 5s));
    });
    a_refused_name_answers_no_memory("tcp::socket::n_connect(uri)", [&] {
        qb::io::tcp::socket socket;
        const int           answer = socket.n_connect(to);
        // On its way: what Windows answers for a local path too
        return taken(answer != 0 && qb::io::socket::connect_in_progress(qb::io::socket::get_last_errno()) ? 0 : answer);
    });
#ifndef _WIN32 // no AF_UNIX datagram socket there
    a_refused_name_answers_no_memory("udp::socket::bind(uri)", [&] {
        qb::io::udp::socket socket;
        const int           answer = socket.bind(at);
        const int           error  = qb::io::socket::get_last_errno();
        socket.close();
        armed.nth = -1;
        bound.remove();
        qb::io::socket::set_last_errno(error);
        return answer;
    });
#endif
}

TEST(SocketRefusedAllocation, AConnectByAHostAnswersThatThereIsNoMemory) {
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto        port = listener.local_endpoint().port();
    const std::string host = "127.0.0.1";
    const qb::io::uri uri("tcp://127.0.0.1:" + std::to_string(port));
    const auto        taken = [&](int const answer) {
        const int error = qb::io::socket::get_last_errno();
        armed.nth       = -1;
        if (answer == 0) {
            qb::io::tcp::socket peer;
            EXPECT_EQ(listener.accept(peer), 0);
        }
        qb::io::socket::set_last_errno(error);
        return answer;
    };
    a_refused_name_answers_no_memory("tcp::socket::connect_v4()", [&] {
        qb::io::tcp::socket socket;
        return taken(socket.connect_v4(host, port));
    });
    a_refused_name_answers_no_memory("tcp::socket::connect(uri)", [&] {
        qb::io::tcp::socket socket;
        return taken(socket.connect(uri));
    });
    a_refused_name_answers_no_memory("tcp::socket::connect(uri, timeout)", [&] {
        qb::io::tcp::socket socket;
        return taken(socket.connect(uri, 5s));
    });
    const auto begun = [&](qb::io::tcp::socket &socket, int answer) { // under way, or connected
        const int error = qb::io::socket::get_last_errno();
        if (answer != 0 && qb::io::socket_no_error(error))
            answer = 0;
        armed.nth = -1;
        if (answer == 0) {
            qb::io::tcp::socket peer;
            EXPECT_EQ(listener.accept(peer), 0);
        }
        socket.close();
        qb::io::socket::set_last_errno(error);
        return answer;
    };
    a_refused_name_answers_no_memory("tcp::socket::n_connect_v4()", [&] {
        qb::io::tcp::socket socket;
        return begun(socket, socket.n_connect_v4(host, port));
    });
    a_refused_name_answers_no_memory("tcp::socket::n_connect(uri)", [&] {
        qb::io::tcp::socket socket;
        return begun(socket, socket.n_connect(uri));
    });
}

/// A datagram transport on the loopback, and a socket that sends to it.
class RefusedDatagram : public ::testing::Test {
protected:
    void
    SetUp() override {
        ASSERT_EQ(transport.transport().bind_v4(0, "127.0.0.1"), 0);
        ASSERT_EQ(peer.bind_v4(0, "127.0.0.1"), 0);
        at = transport.transport().local_endpoint();
    }
    void
    send(std::string const &datagram) {
        ASSERT_EQ(peer.write(datagram.data(), datagram.size(), at), static_cast<int>(datagram.size()));
    }
    [[nodiscard]] std::string
    kept() {
        std::string text(transport.in().begin(), transport.in().size());
        transport.in().reset();
        return text;
    }

    qb::io::transport::udp transport;
    qb::io::udp::socket    peer;
    qb::io::endpoint       at;
};

TEST_F(RefusedDatagram, IsReadWholeWithoutRoomForTheLargest) {
    const std::string datagram(3000, 'd');
    ASSERT_NO_FATAL_FAILURE(send(datagram));
    armed.from        = 60000; // the room a read takes for the largest datagram there is; never this one's
    const int ret     = transport.read();
    const int refused = armed.refused;
    armed             = refusal{};
    EXPECT_GE(refused, 1) << "the premise: the read asks for the largest datagram's room";
    EXPECT_EQ(ret, 3000);
    EXPECT_EQ(kept(), datagram);
    EXPECT_EQ(transport.dropped_reads(), 0u);
    EXPECT_EQ(transport.getSource().port(), peer.local_endpoint().port());
}

TEST_F(RefusedDatagram, IsDroppedWithoutMemoryToKeepItAndTheNextIsRead) {
    ASSERT_NO_FATAL_FAILURE(send(std::string(8000, 'd'))); // past the room a new buffer has
    ASSERT_NO_FATAL_FAILURE(send("the next one"));
    armed.from      = 0;
    const int ret   = transport.read();
    const int error = qb::io::socket::get_last_errno();
    armed           = refusal{};
    EXPECT_EQ(ret, qb::io::ErrDatagramDropped);
    EXPECT_EQ(error, qb::io::socket_error_no_memory);
    EXPECT_EQ(transport.dropped_reads(), 1u);
    EXPECT_EQ(transport.in().size(), 0u) << "nothing of the dropped datagram stays";
    EXPECT_EQ(transport.read(), 12);
    EXPECT_EQ(kept(), "the next one");
}

TEST_F(RefusedDatagram, PublishedWithoutMemoryQueuesNothing) {
    const std::string datagram(8000, 'd'); // past the room a new buffer has
    armed.from        = 0;
    char const *kept  = transport.publish_to(qb::io::endpoint(peer.local_endpoint()), datagram.data(), datagram.size());
    const int   error = qb::io::socket::get_last_errno();
    armed             = refusal{};
    EXPECT_EQ(kept, nullptr);
    EXPECT_EQ(error, qb::io::socket_error_no_memory);
    EXPECT_EQ(transport.pendingWrite(), 0u);
    ASSERT_NE(transport.publish_to(qb::io::endpoint(peer.local_endpoint()), "whole", 5), nullptr);
    EXPECT_GT(transport.write(), 0);
    char             text[16];
    qb::io::endpoint from;
    EXPECT_EQ(peer.read(text, sizeof text, from), 5);
}

// The pool of the offloads is made by the first call that asks for it, with what its queue asks for: one that cannot be
// made answers so, and the next call makes it.
TEST(OffloadPool, OneThereIsNoMemoryForIsMadeByTheNextCall) {
    armed.from         = 0;
    auto const stats   = qb::io::async::current_offload_stats();
    const bool taken   = qb::io::async::set_offload_threads(3);
    const int  refused = armed.refused;
    armed              = refusal{};
    EXPECT_EQ(stats.submitted, 0u);
    EXPECT_EQ(taken, refused == 0) << "a number of threads is taken by a pool that exists, and by it alone";
    EXPECT_TRUE(qb::io::async::set_offload_threads(3));
}

#ifdef QB_HAS_SSL

using qb::io::ssl::Context;

/// A TLS client connected to a server on a thread of its own, which holds the connection until the case ends.
class RefusedTlsAnswer : public ::testing::Test {
protected:
    void
    SetUp() override {
        ASSERT_TRUE(qb::io::test::require_ssl_files());
        listener.init(
            Context::server(qb::io::test::ssl_resource_path("cert.pem"), qb::io::test::ssl_resource_path("key.pem")).alpn({protocol}));
        ASSERT_TRUE(listener.context().ok()) << listener.context().error();
        ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
        server = std::thread([this] {
            qb::io::tcp::ssl::socket peer;
            if (!qb::io::test::accept_within(listener, peer))
                return;
            while (!over && peer.handshake_status() == 0)
                std::this_thread::sleep_for(1ms);
            while (!over)
                std::this_thread::sleep_for(1ms);
        });
        client.insecure().alpn({protocol});
        ASSERT_EQ(client.connect_v4("127.0.0.1", listener.local_endpoint().port()), 0);
        ASSERT_TRUE(client.handshake_complete());
    }
    void
    TearDown() override {
        over = true;
        if (server.joinable())
            server.join();
        ERR_clear_error();
    }

    /// Asks the session @p question with each of its allocations refused in turn: `std::bad_alloc` each time, and nothing
    /// else, then the answer it gives with memory.
    template <typename Question>
    void
    is_thrown_out(char const *const door, bool const always_asks, Question const &question) {
        SCOPED_TRACE(door);
        const auto expected = question();
        EXPECT_FALSE(expected.empty()) << "the premise: there is something to hand back";
        int refusals = 0;
        for (int nth = 0;; ++nth) {
            ASSERT_LT(nth, max_allocations) << "the control was never reached";
            try {
                auto answer = expected;
                if (with_a_refusal(nth, [&] { answer = question(); }) == 0) {
                    EXPECT_EQ(answer.size(), expected.size());
                    break;
                }
                ADD_FAILURE() << "allocation " << nth << " refused, and an answer of " << answer.size() << " all the same";
            } catch (std::bad_alloc const &) {
                ++refusals;
            }
        }
        EXPECT_TRUE(refusals >= 1 || !always_asks) << "the premise: the call asks for memory";
    }

    std::string const          protocol = "a-protocol-whose-name-no-small-string-holds";
    qb::io::tcp::ssl::listener listener;
    qb::io::tcp::ssl::socket   client{Context::client()};
    std::atomic<bool>          over{false};
    std::thread                server;
};

TEST_F(RefusedTlsAnswer, IsThrownOutNeverEmpty) {
    is_thrown_out("get_peer_certificate_details()", true, [&] {
        auto const details = client.get_peer_certificate_details();
        return details.subject + details.issuer + details.serial_number + details.signature_algorithm
               + std::to_string(details.subject_alternative_names.size());
    });
    is_thrown_out("get_peer_certificate_chain()", true, [&] { return client.get_peer_certificate_chain(); });
    is_thrown_out("tls_server_end_point()", true, [&] { return client.tls_server_end_point(); });
    is_thrown_out("get_alpn_selected_protocol()", true, [&] { return client.get_alpn_selected_protocol(); });
    is_thrown_out("get_negotiated_cipher_suite()", false, [&] { return client.get_negotiated_cipher_suite(); });
    is_thrown_out("get_negotiated_tls_version()", false, [&] { return client.get_negotiated_tls_version(); });
    ERR_raise(ERR_LIB_USER, 101);
    is_thrown_out("get_last_ssl_error_string()", true, [&] { return client.get_last_ssl_error_string(); });
}

/// The server name a client's session carries.
std::string
server_name(qb::io::tcp::ssl::socket const &client) {
    char const *const name = SSL_get_servername(client.ssl_handle(), TLSEXT_NAMETYPE_host_name);
    return name ? name : "";
}

TEST(RefusedTlsSetting, KeepsTheOneBefore) {
    // The second past the room any standard library makes for the first
    const std::string        first = "the-first-name.of-a-server.example", second = "the-second-name." + std::string(60, 'l') + "onger.example";
    qb::io::tcp::ssl::socket client{Context::client()};
    ASSERT_TRUE(client.set_sni_hostname(first));
    ASSERT_TRUE(client.set_alpn_protocols({"the-first-protocol-of-all"}));
    bool      kept    = true;
    const int refused = with_a_refusal(0, [&] { kept = client.set_sni_hostname(second); });
    EXPECT_EQ(refused, 1) << "the premise: the name asks for memory";
    EXPECT_FALSE(kept);
    const std::vector<std::string> protocols{"the-second-protocol-of-all", "the-third-protocol-of-all"};
    int                            refusals = 0;
    for (int nth = 0; nth < max_allocations; ++nth) {
        if (with_a_refusal(nth, [&] { kept = client.set_alpn_protocols(protocols); }) == 0)
            break;
        ++refusals;
        EXPECT_FALSE(kept) << "allocation " << nth << " refused";
    }
    EXPECT_GE(refusals, 3) << "the premise: the list and each name ask for memory";
    EXPECT_TRUE(kept) << "the control";
    ASSERT_EQ(client.init_client(), 0);
    EXPECT_EQ(server_name(client), first);
    ERR_clear_error();
}

TEST(RefusedTlsSetting, AClientIsNeverSetUpWithoutItsServersName) {
    const std::string name     = "a-server-whose-name.no-small-string-holds.example";
    int               refusals = 0;
    for (int nth = 0;; ++nth) {
        ASSERT_LT(nth, max_allocations) << "the control was never reached";
        qb::io::tcp::ssl::socket client{Context::client().alpn({"a-protocol-whose-name-no-small-string-holds"})};
        client.alpn({"another-protocol-whose-name-no-small-string-holds"});
        int       answer  = 0;
        const int refused = with_a_refusal(nth, [&] { answer = client.init_client(name); });
        if (refused == 0) {
            EXPECT_EQ(answer, 0) << "the control";
            EXPECT_EQ(server_name(client), name);
            break;
        }
        ++refusals;
        EXPECT_NE(answer, 0) << "allocation " << nth << " refused, the client set up as " << server_name(client);
        ERR_clear_error();
    }
    EXPECT_GE(refusals, 2) << "the premise: the name and the protocols ask for memory";
}

#endif // QB_HAS_SSL

} // namespace socket_refused_allocation_test
