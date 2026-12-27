/**
 * @file qb/tests/io/system/tls/tls-refused-handshake.cpp
 * @brief A client whose TLS handshake a server refuses reads the server's alert, whatever it was sending (Huly QB-1414).
 *
 * OpenSSL writes the alert that says why, and the connection then ends. What the client had sent by then is still
 * unread at the server: the rest of its own flight, and with TLS 1.3, where the client is done before the server has
 * judged it, the request it sent at once. A close with input unread is a reset, which on Windows drops what the client
 * has received and not read, and on every system fails the write the client is making. So the server shuts its sending
 * side only, and its loop closes the descriptor after the client, as it closes a connection the server ended itself
 * (`detail::close_after_peer`, Huly QB-1270), with the same bounds.
 *
 * Every io object that carries a handshake is a row: a server's session, one that queued output before the handshake,
 * a standalone object, one that only reads and one that only writes. The bounds follow: how many descriptors a loop
 * holds for clients that never close, for how long, and how much of a client that goes on sending it reads. Then what
 * is not held: a session whose linger() is zero, a client that refused the server, a failure after the handshake. Last, a
 * refusal outside a loop: nothing waits, and no loop is built.
 *
 * The cases drive their clients by hand, so that what has reached the server when it judges is known.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup IO
 */

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include <openssl/err.h>
#include <openssl/ssl.h>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/async/lingering_close.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/ssl/listener.h>
#include <qb/io/tcp/ssl/socket.h>
#include <qb/io/transport/stcp.h>
#include <qb/system/allocator/pipe.h>

#include "../../shared/close_after_peer_support.h"
#include "../../shared/tls_pump.h"

using namespace std::chrono_literals;

namespace tls_refused_handshake_test {

using namespace qb::io::test::close_after_peer;
using qb::io::ssl::Context;
using qb::io::ssl::VerifyMode;
using qb::io::test::generated_identity;

/// The reason of a TLS failure of OpenSSL's SSL library, 0 for any other error.
int
reason_of(std::error_code const &error) {
    const auto code = static_cast<unsigned long>(error.value());
    return error.category() == qb::io::ssl::openssl_category() && ERR_GET_LIB(code) == ERR_LIB_SSL ? ERR_GET_REASON(code) : 0;
}

/// What the io object under test saw.
struct State {
    int           ended      = 0;
    int           destroyed  = 0;
    int           reason     = 0; ///< `reason_of()` what it was told
    bool          open       = false;
    unsigned      peer_port  = 0;
    ::socket_type handle     = qb::io::invalid_socket;
    SSL          *ssl        = nullptr;
    qb::duration  linger     = 60s; ///< long: what ends a close here is the client, or the case's own bound
    bool          speaks     = false;
    int           registered = 0;
};
State *g_state = nullptr;

template <typename Transport>
void
note_the_end(Transport &transport) {
    ++g_state->ended;
    g_state->reason    = reason_of(transport.tls_failure());
    g_state->open      = transport.is_open();
    g_state->peer_port = transport.peer_endpoint().port();
}

class Server;

class Session : public qb::io::use<Session>::tcp::ssl::client<Server> {
public:
    using Protocol = qb::protocol::text::command<Session>;

    explicit Session(IOServer &server)
        : client(server) {}
    ~Session() {
        ++g_state->destroyed;
    }

    void
    on(Protocol::message &&) {}
    void
    on(qb::io::async::event::disconnected &&) {
        note_the_end(this->transport());
    }
};

class Server : public qb::io::use<Server>::tcp::ssl::server<Session> {
public:
    void
    on(IOSession &session) {
        session.set_linger(g_state->linger);
        g_state->handle = session.transport().native_handle();
        g_state->ssl    = session.transport().ssl_handle();
        ++g_state->registered;
        if (g_state->speaks) // a greeting, queued before the handshake: it can never leave
            session.publish(std::string("hello"));
    }
};

/// A standalone object given the socket a listener accepted.
class Standalone : public qb::io::use<Standalone>::tcp::ssl::client<> {
public:
    using Protocol = qb::protocol::text::command<Standalone>;

    void
    on(Protocol::message &&) {}
    void
    on(qb::io::async::event::disconnected &&) {
        note_the_end(this->transport());
    }
};

/// The same on `output<>` alone: it steps the handshake although it reads nothing.
class Writer : public qb::io::async::output<Writer> {
    qb::io::tcp::ssl::socket  _transport;
    qb::allocator::pipe<char> _out;

public:
    qb::io::tcp::ssl::socket &
    transport() noexcept {
        return _transport;
    }
    qb::allocator::pipe<char> &
    out() noexcept {
        return _out;
    }
    [[nodiscard]] std::size_t
    pendingWrite() const noexcept {
        return _out.size();
    }
    [[nodiscard]] std::size_t
    max_write_buffer_size() const noexcept {
        return static_cast<std::size_t>(-1);
    }
    int
    write() noexcept {
        if (_out.empty())
            return 0;
        const int ret = _transport.write(_out.begin(), _out.size());
        if (ret > 0)
            _out.free_front(static_cast<std::size_t>(ret));
        return ret;
    }
    void
    on(qb::io::async::event::disconnected &&) {
        note_the_end(_transport);
    }
};

/// A protocol that never finds a message.
template <typename IO>
class NoMessage : public qb::io::async::AProtocol<IO> {
public:
    explicit NoMessage(IO &io) noexcept
        : qb::io::async::AProtocol<IO>(io) {}

    std::size_t
    getMessageSize() noexcept final {
        return 0u;
    }
    void
    onMessage(std::size_t) noexcept final {}
    void
    reset() noexcept final {}
};

/// The same on `input<>` alone.
class Reader : public qb::io::async::input<Reader> {
    qb::io::tcp::ssl::socket  _transport;
    qb::allocator::pipe<char> _in;

public:
    qb::io::tcp::ssl::socket &
    transport() noexcept {
        return _transport;
    }
    qb::allocator::pipe<char> &
    in() noexcept {
        return _in;
    }
    [[nodiscard]] std::size_t
    pendingRead() const noexcept {
        return _in.size();
    }
    int
    read() noexcept {
        constexpr std::size_t chunk = 4096;
        auto *const           into  = _in.allocate_back(chunk);
        const int             ret   = _transport.read(into, chunk);
        _in.free_back(ret > 0 ? chunk - static_cast<std::size_t>(ret) : chunk);
        return ret;
    }
    void
    flush(std::size_t size) noexcept {
        _in.free_front(size);
    }
    void
    eof() noexcept {
        if (_in.empty())
            _in.reset();
        else
            _in.reorder();
    }
    void
    on(qb::io::async::event::disconnected &&) {
        note_the_end(_transport);
    }
};

/// The server's side of one connection: an io object of one of the shapes above, on this thread's loop.
class End {
public:
    enum class shape { session, speaking_session, standalone, writer, reader };

    End(shape s, Context context)
        : _shape(s) {
        if (_shape == shape::session || _shape == shape::speaking_session) {
            g_state->speaks = _shape == shape::speaking_session;
            _server         = std::make_unique<Server>();
            _server->transport().init(std::move(context));
            EXPECT_EQ(_server->transport().listen_v4(0, "127.0.0.1"), 0);
            port = _server->transport().local_endpoint().port();
            _server->start();
        } else {
            _listener.init(std::move(context));
            EXPECT_EQ(_listener.listen_v4(0, "127.0.0.1"), 0);
            port = _listener.local_endpoint().port();
        }
    }

    /// The connection that is waiting is accepted, and its object started.
    void
    take() {
        const int before = g_state->registered;
        if (_server) {
            ASSERT_TRUE(pump_while_not([&] { return g_state->registered > before; }));
            return;
        }
        qb::io::tcp::ssl::socket accepted;
        ASSERT_TRUE(qb::io::test::wait_acceptable_within(_listener.native_handle()));
        ASSERT_EQ(_listener.accept(accepted), 0);
        g_state->handle = accepted.native_handle();
        g_state->ssl    = accepted.ssl_handle();
        const auto run  = [&](auto &object) {
            object              = std::make_unique<typename std::remove_reference_t<decltype(object)>::element_type>();
            object->transport() = std::move(accepted);
            if constexpr (requires { object->set_linger(g_state->linger); })
                object->set_linger(g_state->linger);
            if constexpr (std::is_same_v<decltype(object), std::unique_ptr<Reader> &>)
                object->template switch_protocol<NoMessage<Reader>>(*object);
            object->start();
        };
        if (_shape == shape::standalone)
            run(_standalone);
        else if (_shape == shape::writer)
            run(_writer);
        else
            run(_reader);
    }

    std::uint16_t port = 0;

private:
    shape                       _shape;
    std::unique_ptr<Server>     _server;
    qb::io::tcp::ssl::listener  _listener;
    std::unique_ptr<Standalone> _standalone;
    std::unique_ptr<Writer>     _writer;
    std::unique_ptr<Reader>     _reader;
};

/// What the client was told: why the server refused it, or the error of the call that failed.
struct Told {
    int         reason = 0;
    int         error  = 0;
    std::string call   = "nothing";
};

/// A client, driven by the case: it does what a program does, and stops at the first call that fails.
class TlsClient {
public:
    qb::io::tcp::ssl::socket socket;
    Told                     told;

    explicit TlsClient(Context context)
        : socket(std::move(context)) {}

    void
    open(std::uint16_t port) {
        const int ret = socket.n_connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
        const int err = qb::io::socket::get_last_errno();
        ASSERT_TRUE(ret == 0 || qb::io::socket_no_error(err)) << "n_connect: error " << err;
    }

    /// One step; whether the whole of the client's side is sent: over TLS 1.3 its handshake is complete then, over
    /// TLS 1.2 it waits for the server's last word.
    [[nodiscard]] bool
    sent_its_side() {
        const int status = socket.handshake_status();
        if (status < 0)
            fail("handshake");
        return status == 1 || SSL_get_state(socket.ssl_handle()) == TLS_ST_CW_FINISHED;
    }

    /// Writes what is left of `request`, as far as the socket takes it.
    void
    send(std::string const &request) {
        while (told.call == "nothing" && _sent < request.size()) {
            const int n = socket.write(request.data() + _sent, request.size() - _sent);
            if (n < 0)
                return fail("write");
            if (n == 0)
                return;
            _sent += static_cast<std::size_t>(n);
        }
    }
    [[nodiscard]] std::size_t
    sent() const noexcept {
        return _sent;
    }

    /// Reads once: the answer it waits for, or why there is none.
    void
    read() {
        char      octets[256];
        const int n = socket.read(octets, sizeof octets);
        if (n > 0)
            told.call = "an answer";
        else if (n < 0 && !qb::io::socket::not_recv_error(qb::io::socket::get_last_errno()))
            fail("read");
    }

private:
    void
    fail(char const *call) {
        told.error  = qb::io::socket::get_last_errno();
        told.reason = reason_of(socket.tls_failure());
        told.call   = call;
    }
    std::size_t _sent = 0;
};

/// The octets `s` holds that nobody read.
std::size_t
unread(::socket_type s) {
#ifdef _WIN32
    u_long held = 0;
#else
    int held = 0;
#endif
    return ::QB_IOCTLSOCKET(s, FIONREAD, &held) == 0 ? static_cast<std::size_t>(held) : 0u;
}

class TlsRefusedHandshake : public CleanLoop {
protected:
    State              state;
    generated_identity authority{"qb-refusing-authority", nullptr, generated_identity::role::authority};
    generated_identity server_leaf{"localhost", &authority};

    void
    SetUp() override {
        ASSERT_TRUE(authority.ok() && server_leaf.ok()) << "could not generate the identities";
        g_state = &state;
        CleanLoop::SetUp();
    }
    void
    TearDown() override {
        CleanLoop::TearDown();
        g_state = nullptr;
    }

    /// A server that requires a certificate of `authority`.
    [[nodiscard]] Context
    demanding() const {
        return server_leaf.context().trust(authority.cert()).verify(VerifyMode::peer_require);
    }
    /// A client that knows the server and presents nothing.
    [[nodiscard]] Context
    anonymous() const {
        return Context::client().trust(authority.cert());
    }

    /// The client's whole side of the handshake has reached the server, and nothing of it was judged: the loop has run no
    /// pass since the client sent it.
    void
    bring_to_the_verdict(End &end, TlsClient &client) {
        ASSERT_NO_FATAL_FAILURE(client.open(end.port));
        ASSERT_NO_FATAL_FAILURE(end.take());
        const auto deadline = steady::now() + kHangBound;
        while (!client.sent_its_side()) {
            ASSERT_EQ(client.told.call, "nothing") << "the client's handshake failed before the server judged it";
            ASSERT_LT(steady::now(), deadline);
            qb::io::async::run(EVRUN_NOWAIT);
            std::this_thread::sleep_for(1ms);
        }
        ASSERT_EQ(state.ended, 0);
    }

    /// Waits, no pass run, until all the client has written is in the server's socket.
    void
    all_of_it_waits_at_the_server(TlsClient &client) {
        const auto written  = BIO_number_written(SSL_get_wbio(client.socket.ssl_handle()));
        const auto taken    = BIO_number_read(SSL_get_rbio(state.ssl));
        const auto deadline = steady::now() + kHangBound;
        while (unread(state.handle) < written - taken) {
            ASSERT_LT(steady::now(), deadline) << unread(state.handle) << " octets of " << written - taken;
            std::this_thread::sleep_for(1ms);
        }
    }
};

} // namespace tls_refused_handshake_test

using namespace tls_refused_handshake_test;

// What the client had sent waits unread when the server refuses it: the rest of its flight, and over TLS 1.3 a small
// request too. Whatever object carries the server's side, the client is told why, and the server says the same reason.
TEST_F(TlsRefusedHandshake, AClientIsToldWhyWhateverItHadSent) {
    const struct {
        const char *what;
        End::shape  shape;
    } ends[] = {
        {"a server's session", End::shape::session},
        {"a session that spoke first", End::shape::speaking_session},
        {"a standalone object", End::shape::standalone},
        {"an object that only writes", End::shape::writer},
        {"an object that only reads", End::shape::reader}
    };
    const generated_identity stranger{"qb-stranger-authority", nullptr, generated_identity::role::authority};
    const generated_identity unknown{"qb-unknown-client", &stranger};
    ASSERT_TRUE(stranger.ok() && unknown.ok());
    const struct {
        const char *what;
        int         version;
        bool        presents; // a certificate of another authority
        bool        requests; // sends a request at once: TLS 1.3 alone lets it
        int         told, says;
    } clients[] = {
        {"TLS 1.2, no certificate", TLS1_2_VERSION, false, false, SSL_R_SSLV3_ALERT_HANDSHAKE_FAILURE, SSL_R_PEER_DID_NOT_RETURN_A_CERTIFICATE},
        {"TLS 1.2, another authority's", TLS1_2_VERSION, true, false, SSL_R_TLSV1_ALERT_UNKNOWN_CA, SSL_R_CERTIFICATE_VERIFY_FAILED},
        {"TLS 1.3, no certificate", TLS1_3_VERSION, false, true, SSL_R_TLSV13_ALERT_CERTIFICATE_REQUIRED,
         SSL_R_PEER_DID_NOT_RETURN_A_CERTIFICATE},
        {"TLS 1.3, another authority's", TLS1_3_VERSION, true, true, SSL_R_TLSV1_ALERT_UNKNOWN_CA, SSL_R_CERTIFICATE_VERIFY_FAILED},
    };
    for (const auto &side : ends)
        for (const auto &row : clients) {
            SCOPED_TRACE(std::string(side.what) + ", " + row.what);
            state = State{};
            End  end{side.shape, demanding()};
            auto context = anonymous();
            if (row.presents)
                context.identity(unknown.cert(), unknown.key());
            ASSERT_EQ(SSL_CTX_set_max_proto_version(context.native(), row.version), 1);
            TlsClient client{context};
            ASSERT_NO_FATAL_FAILURE(bring_to_the_verdict(end, client));
            if (row.requests) {
                client.send("a request sent at once");
                ASSERT_EQ(client.told.call, "nothing") << "error " << client.told.error;
            }
            ASSERT_NO_FATAL_FAILURE(all_of_it_waits_at_the_server(client));

            const auto handle = state.handle;
            ASSERT_TRUE(pump_while_not([&] { return state.ended == 1; }));
            EXPECT_EQ(state.reason, row.says);
            EXPECT_TRUE(state.open) << "on(event::disconnected&&) sees the transport as the connection left it";
            EXPECT_NE(state.peer_port, 0u);
            EXPECT_EQ(closing(), 1u) << "the client is still there: the loop closes the descriptor after it";
            EXPECT_EQ(state.destroyed, side.shape == End::shape::session || side.shape == End::shape::speaking_session ? 1 : 0)
                << "the server releases its session at once";

            ASSERT_TRUE(pump_while_not([&] {
                client.read();
                return client.told.call != "nothing";
            }));
            EXPECT_EQ(client.told.reason, row.told) << "its " << client.told.call << " failed with error " << client.told.error;

            client.socket.close();
            EXPECT_TRUE(pump_while_not([&] { return closing() == 0u; })) << "the client closed: the descriptor must close";
            EXPECT_FALSE(descriptor_open(handle));
        }
}

// A request larger than the sockets hold: the client is still writing it when the server refuses. Its writes are taken
// until it is done, and its read is told why. A close in its middle fails the write instead, on every system: the
// client is told of a broken connection.
TEST_F(TlsRefusedHandshake, AClientStillSendingItsRequestIsToldWhy) {
    End       end{End::shape::session, demanding()};
    TlsClient client{anonymous().min_version(qb::io::ssl::TlsVersion::v1_3)};
    ASSERT_NO_FATAL_FAILURE(bring_to_the_verdict(end, client));
    const std::string request(std::size_t{8} << 20, 'r');
    client.send(request);
    ASSERT_EQ(client.told.call, "nothing") << "error " << client.told.error;
    ASSERT_LT(client.sent(), request.size()) << "the sockets held the whole request: the case proves nothing";

    ASSERT_TRUE(pump_while_not([&] {
        client.send(request);
        return client.told.call != "nothing" || client.sent() == request.size();
    }));
    EXPECT_EQ(client.sent(), request.size()) << "its " << client.told.call << " failed with error " << client.told.error;
    EXPECT_EQ(state.ended, 1) << "the server judged it while it was sending";
    ASSERT_TRUE(pump_while_not([&] {
        if (client.told.call == "nothing")
            client.read();
        return client.told.call != "nothing";
    }));
    EXPECT_EQ(client.told.reason, SSL_R_TLSV13_ALERT_CERTIFICATE_REQUIRED)
        << "its " << client.told.call << " failed with error " << client.told.error;
}

// Clients that are refused and never close: the loop holds the descriptors of the last ones, up to its cap, and the
// server holds no session of any.
TEST_F(TlsRefusedHandshake, ClientsThatNeverCloseAreHeldInNumber) {
    const std::size_t cap = qb::io::async::detail::closing_sockets_cap();
    // refused at their first message, for its version: nothing of theirs is unread
    End                                     end{End::shape::session, server_leaf.context().min_version(qb::io::ssl::TlsVersion::v1_3)};
    const auto                              old = anonymous().max_version(qb::io::ssl::TlsVersion::v1_2);
    std::vector<std::unique_ptr<TlsClient>> clients;
    std::vector<::socket_type>              handles;
    for (std::size_t i = 0; i < cap + 4; ++i) {
        clients.push_back(std::make_unique<TlsClient>(old));
        ASSERT_NO_FATAL_FAILURE(clients.back()->open(end.port));
        ASSERT_NO_FATAL_FAILURE(end.take());
        handles.push_back(state.handle);
        ASSERT_TRUE(pump_while_not([&] {
            // It says its first message and reads nothing: a client that reads the alert ends its connection.
            if (auto &socket = clients.back()->socket; BIO_number_written(SSL_get_wbio(socket.ssl_handle())) == 0)
                static_cast<void>(socket.handshake_status());
            return state.ended == static_cast<int>(i + 1);
        }));
        EXPECT_EQ(state.reason, SSL_R_UNSUPPORTED_PROTOCOL);
        EXPECT_EQ(state.destroyed, static_cast<int>(i + 1));
        EXPECT_EQ(closing(), std::min(i + 1, cap));
    }
    // The last ones each have a descriptor of their own: none of them was closed for a later one.
    for (std::size_t i = 4; i < handles.size(); ++i)
        EXPECT_TRUE(descriptor_open(handles[i])) << "client " << i;
    clients.clear();
    EXPECT_TRUE(pump_while_not([] { return closing() == 0u; }));
}

// ...and in time: at their session's linger() each is closed, the client still there. A linger() of zero holds nothing.
TEST_F(TlsRefusedHandshake, AClientThatNeverClosesIsHeldForTheLinger) {
    for (const qb::duration linger : {qb::duration{200ms}, qb::duration::zero()}) {
        SCOPED_TRACE(linger == qb::duration::zero() ? "no linger" : "a linger");
        state        = State{};
        state.linger = linger;
        End       end{End::shape::session, demanding()};
        TlsClient client{anonymous()};
        ASSERT_NO_FATAL_FAILURE(bring_to_the_verdict(end, client));
        ASSERT_NO_FATAL_FAILURE(all_of_it_waits_at_the_server(client));
        const auto handle = state.handle;
        while (state.ended == 0) // looked at after the very pass that refused it
            qb::io::async::run(EVRUN_NOWAIT);
        EXPECT_EQ(closing(), linger == qb::duration::zero() ? 0u : 1u);
        EXPECT_EQ(state.destroyed, 1);
        EXPECT_TRUE(pump_while_not([] { return closing() == 0u; })) << "the client never closes: the linger must end it";
        EXPECT_FALSE(descriptor_open(handle));
    }
}

// ...and in octets: one that goes on sending is cut, long before its linger.
TEST_F(TlsRefusedHandshake, AClientThatGoesOnSendingIsCut) {
    End       end{End::shape::session, demanding()};
    TlsClient client{anonymous().min_version(qb::io::ssl::TlsVersion::v1_3)};
    ASSERT_NO_FATAL_FAILURE(bring_to_the_verdict(end, client));
    const std::size_t budget = qb::io::async::detail::closing_socket_byte_budget();
    const std::string flood(8 * budget, 'f');
    ASSERT_TRUE(pump_while_not([&] {
        client.send(flood);
        return client.told.call != "nothing" || client.sent() == flood.size();
    }));
    EXPECT_EQ(client.told.call, "write");
    EXPECT_GE(client.sent(), budget / 2) << "it was cut before the budget";
    EXPECT_LT(client.sent(), flood.size()) << "the server read all of it";
    EXPECT_EQ(closing(), 0u);
}

// The client refuses the server, whose authority it does not know: the alert is the client's, the server has nothing to
// say, and its descriptor closes with its session although the client keeps its connection open.
TEST_F(TlsRefusedHandshake, AClientThatRefusedTheServerIsNotWaitedFor) {
    for (const int version : {TLS1_2_VERSION, TLS1_3_VERSION}) {
        SCOPED_TRACE(version == TLS1_2_VERSION ? "TLS 1.2" : "TLS 1.3");
        state = State{};
        End  end{End::shape::session, server_leaf.context()};
        auto context = Context::adopt(SSL_CTX_new(TLS_client_method())).verify(VerifyMode::peer); // trusts nobody
        ASSERT_EQ(SSL_CTX_set_max_proto_version(context.native(), version), 1);
        // OpenSSL alone, on a plain socket: nothing ends the connection behind its alert.
        const std::unique_ptr<SSL, void (*)(SSL *)> client{SSL_new(context.native()), SSL_free};
        qb::io::tcp::socket                         tcp;
        ASSERT_TRUE(client);
        ASSERT_EQ(tcp.connect_v4("127.0.0.1", end.port), qb::io::SocketStatus::Done);
        tcp.set_nonblocking(true);
        ASSERT_TRUE(qb::io::ssl::attach_socket(client.get(), tcp.native_handle()));
        SSL_set_connect_state(client.get());
        ASSERT_NO_FATAL_FAILURE(end.take());
        ASSERT_TRUE(pump_while_not([&] {
            if (state.ended == 0)
                static_cast<void>(SSL_do_handshake(client.get()));
            return state.ended == 1;
        }));
        ERR_clear_error();
        EXPECT_EQ(SSL_get_verify_result(client.get()), X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY);
        EXPECT_EQ(state.reason, SSL_R_TLSV1_ALERT_UNKNOWN_CA);
        EXPECT_EQ(closing(), 0u) << "the client said the last word: there is nothing for it to read";
        EXPECT_EQ(state.destroyed, 1);
        EXPECT_FALSE(descriptor_open(state.handle));
    }
}

// A failure after the handshake is not a refusal: what the client sends then is no TLS record, and the session ends as it
// does after any error of its transport, its descriptor closed with it.
TEST_F(TlsRefusedHandshake, AFailureAfterTheHandshakeIsNoRefusal) {
    End       end{End::shape::session, server_leaf.context()};
    TlsClient client{anonymous()};
    ASSERT_NO_FATAL_FAILURE(client.open(end.port));
    ASSERT_NO_FATAL_FAILURE(end.take());
    ASSERT_TRUE(pump_while_not([&] {
        static_cast<void>(client.socket.handshake_status());
        return client.socket.handshake_complete() && SSL_is_init_finished(state.ssl);
    }));
    const std::string noise(64, 'n');
    ASSERT_EQ(::send(client.socket.native_handle(), noise.data(), static_cast<int>(noise.size()), 0), static_cast<int>(noise.size()));
    ASSERT_TRUE(pump_while_not([&] { return state.ended == 1; }));
    EXPECT_NE(state.reason, 0);
    EXPECT_EQ(closing(), 0u);
    EXPECT_EQ(state.destroyed, 1);
    EXPECT_FALSE(descriptor_open(state.handle));
}

// Outside a loop: a thread that accepts and steps the handshake itself, on a blocking socket. The refusal returns at
// once, the client still there and sending nothing, and builds no loop for the thread; the client reads the alert,
// then the end of the stream, although the thread has not closed its socket yet.
TEST_F(TlsRefusedHandshake, ARefusalOutsideALoopWaitsForNothing) {
    for (const int version : {TLS1_2_VERSION, TLS1_3_VERSION}) {
        SCOPED_TRACE(version == TLS1_2_VERSION ? "TLS 1.2" : "TLS 1.3");
        qb::io::tcp::ssl::listener listener{demanding()};
        ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
        auto context = anonymous();
        ASSERT_EQ(SSL_CTX_set_max_proto_version(context.native(), version), 1);
        TlsClient client{context};
        ASSERT_NO_FATAL_FAILURE(client.open(listener.local_endpoint().port()));

        struct Seen {
            int         accepted = -1;
            int         status   = 0;
            int         reason   = 0;
            bool        open     = false;
            std::size_t held     = 99;
            bool        a_loop   = true;
        };
        std::promise<Seen> refused;
        std::promise<void> the_client_was_told;
        auto               seen = refused.get_future();
        std::thread        server([&, told = the_client_was_told.get_future()] {
            Seen                     what;
            qb::io::tcp::ssl::socket socket;
            what.accepted = listener.accept(socket);
            while (what.accepted == 0 && (what.status = socket.handshake_status()) == 0)
                ;
            what.reason = reason_of(socket.tls_failure());
            what.open   = socket.is_open();
            what.held   = closing();
            what.a_loop = qb::io::async::detail::thread_loop().raw != nullptr;
            refused.set_value(what);
            told.wait();
        });
        const auto         deadline = steady::now() + kHangBound;
        while (client.told.call == "nothing" && !client.sent_its_side() && steady::now() < deadline)
            std::this_thread::sleep_for(1ms);
        if (version == TLS1_3_VERSION)
            client.send("a request sent at once");
        const bool returned = seen.wait_for(kHangBound) == std::future_status::ready;
        EXPECT_TRUE(returned) << "the refusal waits for a client that sends nothing more";
        while (client.told.call == "nothing" && steady::now() < deadline) {
            client.read();
            std::this_thread::sleep_for(1ms);
        }
        if (!returned)
            client.socket.close();
        the_client_was_told.set_value();
        server.join();
        ASSERT_TRUE(returned);
        const Seen what = seen.get();
        EXPECT_EQ(what.accepted, 0);
        EXPECT_EQ(what.status, -1);
        EXPECT_EQ(what.reason, SSL_R_PEER_DID_NOT_RETURN_A_CERTIFICATE);
        EXPECT_TRUE(what.open) << "the socket is the thread's to close";
        EXPECT_EQ(what.held, 0u);
        EXPECT_FALSE(what.a_loop) << "a refusal built an event loop for a thread that runs none";
        EXPECT_EQ(client.told.reason, version == TLS1_3_VERSION ? SSL_R_TLSV13_ALERT_CERTIFICATE_REQUIRED : SSL_R_SSLV3_ALERT_HANDSHAKE_FAILURE)
            << "its " << client.told.call << " failed with error " << client.told.error;
    }
}
