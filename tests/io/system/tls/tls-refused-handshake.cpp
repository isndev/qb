/**
 * @file qb/tests/io/system/tls/tls-refused-handshake.cpp
 * @brief A side that ends a connection by a TLS alert lets its peer read it: a refused handshake, on either side, and an
 *        error after the handshake (Huly QB-1414, QB-1426).
 *
 * OpenSSL writes the alert that says why, and the connection then ends. What the peer had sent by then is still
 * unread: the rest of its own flight, and with TLS 1.3, where a client is done before its server has judged it, the
 * request it sent at once. A close with input unread is a reset, which on Windows drops what the peer has received and
 * not read, and on every system fails the write the peer is making. So the side that ends it shuts its sending side
 * only, and its loop closes the descriptor after the peer, as it closes a connection its object ended itself
 * (`detail::close_after_peer`, Huly QB-1270), with the same bounds.
 *
 * Every io object that carries a handshake is a row: a server's session, one that queued output before the handshake,
 * a standalone object, one that only reads and one that only writes; and for a client every form of the connector. The
 * bounds follow: how many descriptors a loop holds for peers that never close and which of them goes first, for how
 * long, and how much of a peer that goes on sending it reads. Then what is not held: a linger() of zero, a connection
 * whose alert was the peer's, or whose stream this side had ended. Last, outside a loop: nothing waits, no loop is built,
 * and a socket the system keeps blocking is not read.
 *
 * The cases drive the other side by hand, so that what has reached the object when it judges is known. The system never
 * refuses to change the mode of a socket: this binary's own `ioctl()` -- the import `__imp_ioctlsocket` on Windows -- does,
 * for the case that asks and on its thread.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup IO
 */

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdarg>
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

#if !defined(_WIN32)
#include <dlfcn.h>
#include <sys/ioctl.h>
#endif

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/async/coroutine.h>
#include <qb/io/async/lingering_close.h>
#include <qb/io/async/tcp/connector.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/ssl/listener.h>
#include <qb/io/tcp/ssl/socket.h>
#include <qb/io/transport/stcp.h>
#include <qb/system/allocator/pipe.h>

#include "../../shared/close_after_peer_support.h"
#include "../../shared/coroutine_test_support.h"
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

/// While one lives, the system refuses to make a socket of this thread non-blocking.
struct modes_kept {
    modes_kept() {
        kept  = true;
        asked = 0;
    }
    ~modes_kept() {
        kept = false;
    }
    modes_kept(modes_kept const &)            = delete;
    modes_kept &operator=(modes_kept const &) = delete;

    static thread_local bool kept;
    static thread_local int  asked; ///< How many calls were refused.

    /// Whether the call that sets `mode` is refused; it is counted then.
    template <typename Mode>
    static bool
    refuses(Mode const *mode) noexcept {
        if (!kept || *mode == 0)
            return false;
        ++asked;
        return true;
    }
};
thread_local bool modes_kept::kept  = false;
thread_local int  modes_kept::asked = 0;

/// What the io object under test saw.
struct State {
    int                   ended      = 0;
    int                   destroyed  = 0;
    int                   reason     = 0; ///< `reason_of()` what it was told
    bool                  open       = false;
    unsigned              peer_port  = 0;
    ::socket_type         handle     = qb::io::invalid_socket;
    SSL                  *ssl        = nullptr;
    qb::duration          linger     = 60s; ///< long: what ends a close here is the client, or the case's own bound
    bool                  speaks     = false;
    int                   registered = 0;
    bool                  holds      = false; ///< `held` is given the server's next session, as a program that keeps it does
    std::shared_ptr<void> held;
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
        if (g_state->holds)
            g_state->held = this->session(session.id());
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

/// One side of a connection: an io object of one of the shapes above, on this thread's loop.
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

    /// A client's side: `give()` it its socket.
    explicit End(shape s)
        : _shape(s) {}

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
        give(std::move(accepted));
    }

    /// An object of the shape takes `socket` and starts.
    void
    give(qb::io::tcp::ssl::socket &&socket) {
        g_state->handle = socket.native_handle();
        g_state->ssl    = socket.ssl_handle();
        const auto run  = [&](auto &object) {
            object              = std::make_unique<typename std::remove_reference_t<decltype(object)>::element_type>();
            object->transport() = std::move(socket);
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

/// What the side the case drives was told: why the other ended the connection, or the error of the call that failed.
struct Told {
    int         reason = 0;
    int         error  = 0;
    std::string call   = "nothing";
};

/// A side driven by the case: it does what a program does, and stops at the first call that fails.
class Driven {
public:
    qb::io::tcp::ssl::socket socket;
    Told                     told;

    Driven() = default;
    explicit Driven(Context context)
        : socket(std::move(context)) {}

    /// One step of its handshake; whether it is complete.
    bool
    step() {
        const int status = socket.handshake_status();
        if (status < 0)
            fail("handshake");
        return status == 1;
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

    /// The octets of its TLS stream the system has taken.
    [[nodiscard]] std::uint64_t
    written() const {
        return BIO_number_written(SSL_get_wbio(socket.ssl_handle()));
    }

    /// Writes on the descriptor, beside its session, a record no key of the session made, and octets after it.
    void
    say_what_is_no_record_of_the_session() {
        std::string octets("\x17\x03\x03\x00\x40", 5); // application data of 64 octets
        octets.append(64 + 4096, 'n');
        ASSERT_EQ(::send(socket.native_handle(), octets.data(), static_cast<int>(octets.size()), 0), static_cast<int>(octets.size()));
        noise = octets.size();
    }
    std::size_t noise = 0;

private:
    void
    fail(char const *call) {
        told.error  = qb::io::socket::get_last_errno();
        told.reason = reason_of(socket.tls_failure());
        told.call   = call;
    }
    std::size_t _sent = 0;
};

/// The client's side, driven by the case.
class TlsClient : public Driven {
public:
    explicit TlsClient(Context context)
        : Driven(std::move(context)) {}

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
        return step() || SSL_get_state(socket.ssl_handle()) == TLS_ST_CW_FINISHED;
    }
};

/// The server's side, driven by the case.
class TlsServer : public Driven {
public:
    explicit TlsServer(Context context)
        : _listener(std::move(context)) {
        EXPECT_EQ(_listener.listen_v4(0, "127.0.0.1"), 0);
        port = _listener.local_endpoint().port();
    }

    void
    take() {
        ASSERT_TRUE(qb::io::test::wait_acceptable_within(_listener.native_handle()));
        ASSERT_EQ(_listener.accept(socket), 0);
    }

    /// Steps until its first flight is sent, and no further: whether it is.
    [[nodiscard]] bool
    sent_its_flight() {
        if (written() == 0 && told.call == "nothing")
            step();
        return written() != 0;
    }

    std::uint16_t port = 0;

private:
    qb::io::tcp::ssl::listener _listener;
};

/// What a connect's completion was given.
struct Completion {
    int             times = 0;
    bool            open  = false;
    std::error_code error;    ///< The connect's: the typed completion's, the awaiter's, or the thread's last error.
    std::error_code recorded; ///< `tls_failure()` of the socket it was given; an awaiter gives none.
};

/// A negotiator with nothing to say: the handshake starts as the TCP connect completes.
struct UpgradeAtOnce {
    static constexpr bool enabled = true;

    qb::io::async::tcp::starttls_action
    advance(qb::io::tcp::socket &, int) noexcept {
        return qb::io::async::tcp::starttls_action::upgrade;
    }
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

/// What the loop holds when it calls a timer started now, `after` from now. The loop calls its timers in the order of their
/// deadlines, those a stopped thread finds past together included: what one finds tells where another's deadline is, and no
/// clock is read.
class Look {
    ev_timer _timer{};

public:
    std::size_t held   = 0;
    bool        called = false;

    explicit Look(qb::duration after) {
        ev_timer_init(&_timer, &Look::at, std::chrono::duration<double>(after).count(), 0.);
        _timer.data = this;
        ev_timer_start(qb::io::async::listener::current.loop(), &_timer);
    }
    ~Look() {
        ev_timer_stop(qb::io::async::listener::current.loop(), &_timer);
    }
    Look(Look const &)            = delete;
    Look &operator=(Look const &) = delete;

private:
    static void
    at(struct ev_loop *, ev_timer *timer, int) {
        auto *const self = static_cast<Look *>(timer->data);
        self->called     = true;
        self->held       = closing();
    }
};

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
        state.held.reset();
        CleanLoop::TearDown();
        g_state = nullptr;
    }

    /// A server that requires a certificate of `authority`.
    [[nodiscard]] Context
    demanding() const {
        return server_leaf.context().trust(authority.cert()).verify(VerifyMode::peer_require);
    }
    /// The server's own context, `version` its last one.
    [[nodiscard]] Context
    serving(int version) const {
        auto context = server_leaf.context();
        EXPECT_EQ(SSL_CTX_set_max_proto_version(context.native(), version), 1);
        return context;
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

    /// The client's request, sent at once and whole: the octets of it that the system has, its session's records among them,
    /// are what the server finds behind the handshake.
    static void
    request_at_once(TlsClient &client, std::string const &request) {
        const auto before   = client.written();
        const auto deadline = steady::now() + kHangBound;
        while (client.sent() < request.size()) {
            ASSERT_LT(steady::now(), deadline) << client.sent() << " octets of " << request.size();
            client.send(request);
            ASSERT_EQ(client.told.call, "nothing") << "error " << client.told.error;
        }
        ASSERT_GE(client.written() - before, request.size());
    }

    /// Waits, no pass run, until all the client has written is in the server's socket.
    void
    all_of_it_waits_at_the_server(TlsClient &client) {
        const auto taken = BIO_number_read(SSL_get_rbio(state.ssl));
        ASSERT_NO_FATAL_FAILURE(waits_at(state.handle, client.written() - taken));
    }

    /// Waits, no pass run, until `octets` are in the socket `handle`.
    static void
    waits_at(::socket_type handle, std::size_t octets) {
        const auto deadline = steady::now() + kHangBound;
        while (unread(handle) < octets) {
            ASSERT_LT(steady::now(), deadline) << unread(handle) << " octets of " << octets;
            std::this_thread::sleep_for(1ms);
        }
    }

    /// The server's flight, its certificate in it, waits at the client, which has judged nothing of it.
    static void
    bring_the_server_to_judgement(TlsServer &server, TlsClient &client) {
        ASSERT_NO_FATAL_FAILURE(client.open(server.port));
        ASSERT_NO_FATAL_FAILURE(server.take());
        const auto deadline = steady::now() + kHangBound;
        while (client.written() == 0) {
            ASSERT_LT(steady::now(), deadline);
            ASSERT_FALSE(client.step());
            std::this_thread::sleep_for(1ms);
        }
        while (!server.sent_its_flight()) {
            ASSERT_LT(steady::now(), deadline);
            ASSERT_EQ(server.told.call, "nothing");
            std::this_thread::sleep_for(1ms);
        }
        ASSERT_NO_FATAL_FAILURE(waits_at(client.socket.native_handle(), server.written()));
    }

    /// Both sides complete the handshake: the object's on the loop, the other by hand.
    void
    complete_the_handshake(Driven &peer) {
        ASSERT_TRUE(pump_while_not([&] { return (peer.socket.handshake_complete() || peer.step()) && SSL_is_init_finished(state.ssl); }))
            << peer.told.call << " " << peer.told.reason;
    }

    /// `peer` reads until it is told something.
    static void
    until_told(Driven &peer) {
        ASSERT_TRUE(pump_while_not([&] {
            if (peer.told.call != "nothing")
                return true;
            if (peer.socket.handshake_complete())
                peer.read();
            else
                peer.step();
            return peer.told.call != "nothing";
        }));
    }
};

#if defined(_WIN32)
int WSAAPI
set_mode_here(SOCKET const socket, long const command, u_long *const value) {
    static auto const windows = reinterpret_cast<decltype(&set_mode_here)>(
        reinterpret_cast<void (*)()>(::GetProcAddress(::GetModuleHandleW(L"ws2_32.dll"), "ioctlsocket")));
    if (command == static_cast<long>(FIONBIO) && modes_kept::refuses(value)) {
        ::WSASetLastError(WSAENOBUFS);
        return SOCKET_ERROR;
    }
    return windows(socket, command, value);
}
#elif defined(__linux__) && !defined(__GLIBC__)
using request_type = int;
#else
using request_type = unsigned long;
#endif

} // namespace tls_refused_handshake_test

using namespace tls_refused_handshake_test;

#if defined(_WIN32)
extern "C" {
extern decltype(&set_mode_here) const __imp_ioctlsocket;
decltype(&set_mode_here) const        __imp_ioctlsocket = &set_mode_here;
}
#else
extern "C" int
ioctl(int const descriptor, request_type const request, ...) noexcept(noexcept(::ioctl(0, request_type{0}))) {
    static auto const systems = reinterpret_cast<int (*)(int, request_type, ...)>(::dlsym(RTLD_NEXT, "ioctl"));
    va_list           rest;
    va_start(rest, request);
    void *const value = va_arg(rest, void *);
    va_end(rest);
    if (request == static_cast<request_type>(FIONBIO) && modes_kept::refuses(static_cast<int const *>(value))) {
        errno = ENOBUFS;
        return -1;
    }
    return systems(descriptor, request, value);
}
#endif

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
                ASSERT_NO_FATAL_FAILURE(request_at_once(client, "a request sent at once"));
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
    // Far less than the request, whatever the system lets a socket hold by itself.
    constexpr int narrow = 256 << 10;
    ASSERT_EQ(client.socket.set_optval(SOL_SOCKET, SO_SNDBUF, narrow), 0);
    ASSERT_EQ(qb::io::socket::set_optval(state.handle, SOL_SOCKET, SO_RCVBUF, narrow), 0);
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
            if (clients.back()->written() == 0)
                static_cast<void>(clients.back()->step());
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

// ...and in time: at its session's linger() each is closed, the client still there. A linger() of zero holds nothing. The
// linger is read off the loop: a timer due just before it finds the descriptor held, one due just after finds it closed.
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
        ASSERT_TRUE(pump_while_not([&] { return state.ended == 1; })); // looked at after the very pass that refused it
        EXPECT_EQ(state.destroyed, 1);
        if (linger == qb::duration::zero()) {
            EXPECT_EQ(closing(), 0u);
            EXPECT_FALSE(descriptor_open(handle));
            continue;
        }
        ASSERT_EQ(closing(), 1u);
        const Look before{linger - 1ms}, after{linger + 1ms}; // from the same pass's time as the linger
        ASSERT_TRUE(pump_while_not([&] { return after.called; }));
        EXPECT_TRUE(before.called);
        EXPECT_EQ(before.held, 1u) << "the descriptor was closed before the linger";
        EXPECT_EQ(after.held, 0u) << "the client never closes: the linger must end it";
        EXPECT_FALSE(descriptor_open(handle));
    }
}

// A session that somebody still holds when its connection ends by its own alert: the descriptor is the loop's or closed,
// whatever its linger(), and the session keeps none.
TEST_F(TlsRefusedHandshake, ASessionThatSomebodyHoldsKeepsNoDescriptor) {
    for (const bool refuses : {true, false})
        for (const qb::duration linger : {qb::duration{60s}, qb::duration::zero()}) {
            SCOPED_TRACE(std::string(refuses ? "a refused handshake" : "an error after the handshake")
                         + (linger == qb::duration::zero() ? ", no linger" : ", a linger"));
            const std::size_t lingers = linger == qb::duration::zero() ? 0 : 1;
            state                     = State{};
            state.linger              = linger;
            state.holds               = true;
            End       end{End::shape::session, refuses ? demanding() : server_leaf.context()};
            TlsClient client{anonymous()};
            if (refuses) {
                ASSERT_NO_FATAL_FAILURE(bring_to_the_verdict(end, client));
                ASSERT_NO_FATAL_FAILURE(all_of_it_waits_at_the_server(client));
            } else {
                ASSERT_NO_FATAL_FAILURE(client.open(end.port));
                ASSERT_NO_FATAL_FAILURE(end.take());
                ASSERT_NO_FATAL_FAILURE(complete_the_handshake(client));
                ASSERT_NO_FATAL_FAILURE(client.say_what_is_no_record_of_the_session());
                ASSERT_NO_FATAL_FAILURE(waits_at(state.handle, client.noise));
            }
            ASSERT_NE(state.held, nullptr) << "nobody holds the session: the case proves nothing";
            ASSERT_TRUE(pump_while_not([&] { return state.ended == 1; }));
            EXPECT_EQ(state.reason, refuses ? SSL_R_PEER_DID_NOT_RETURN_A_CERTIFICATE : SSL_R_DECRYPTION_FAILED_OR_BAD_RECORD_MAC);
            EXPECT_EQ(state.destroyed, 0);
            EXPECT_EQ(closing(), lingers);
            EXPECT_EQ(descriptor_open(state.handle), lingers != 0);
            client.socket.close();
            EXPECT_TRUE(pump_while_not([&] { return closing() == 0u; }));
            EXPECT_FALSE(descriptor_open(state.handle));
            EXPECT_EQ(state.destroyed, 0) << "the session is still held";
            state.held.reset();
            EXPECT_EQ(state.destroyed, 1);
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

// The same refusal, the io object the client's: the server's flight waits unread behind the certificate the client does not
// know. The server is told why, and the client says its own reason.
TEST_F(TlsRefusedHandshake, AServerIsToldWhyItsClientRefusedIt) {
    const generated_identity stranger{"qb-stranger-authority", nullptr, generated_identity::role::authority};
    ASSERT_TRUE(stranger.ok());
    const struct {
        const char *what;
        End::shape  shape;
    } ends[] = {
        {"a standalone object", End::shape::standalone},
        {"an object that only writes", End::shape::writer},
        {"an object that only reads", End::shape::reader}
    };
    for (const auto &side : ends)
        for (const int version : {TLS1_2_VERSION, TLS1_3_VERSION}) {
            SCOPED_TRACE(std::string(side.what) + (version == TLS1_2_VERSION ? ", TLS 1.2" : ", TLS 1.3"));
            state = State{};
            TlsServer server{serving(version)};
            TlsClient client{Context::client().trust(stranger.cert())};
            ASSERT_NO_FATAL_FAILURE(bring_the_server_to_judgement(server, client));
            End end{side.shape};
            end.give(std::move(client.socket));
            ASSERT_TRUE(pump_while_not([&] { return state.ended == 1; }));
            EXPECT_EQ(state.reason, SSL_R_CERTIFICATE_VERIFY_FAILED);
            EXPECT_TRUE(state.open) << "on(event::disconnected&&) sees the transport as the connection left it";
            EXPECT_NE(state.peer_port, 0u);
            EXPECT_EQ(closing(), 1u) << "the server is still there: the loop closes the descriptor after it";

            ASSERT_NO_FATAL_FAILURE(until_told(server));
            EXPECT_EQ(server.told.reason, SSL_R_TLSV1_ALERT_UNKNOWN_CA)
                << "its " << server.told.call << " failed with error " << server.told.error;
            server.socket.close();
            EXPECT_TRUE(pump_while_not([&] { return closing() == 0u; })) << "the server closed: the descriptor must close";
            EXPECT_FALSE(descriptor_open(state.handle));
        }
}

// ...and the client a connector's, in each of its forms, STARTTLS among them: its completion runs once, with the reason of
// the refusal and a socket that is not open, and the server is told why.
TEST_F(TlsRefusedHandshake, AConnectorThatRefusesTheServerSaysItOnceAndTheServerIsToldWhy) {
    namespace tcp = qb::io::async::tcp;
    using Secure  = qb::io::tcp::ssl::socket;
    using qb::io::transport::stcp;
    const qb::io::test::coroutine_scope_cleanup cleanup;
    const generated_identity                    stranger{"qb-stranger-authority", nullptr, generated_identity::role::authority};
    ASSERT_TRUE(stranger.ok());
    const auto knows_another = [&] {
        return Secure{Context::client().trust(stranger.cert())};
    };
    const auto remote = [](std::uint16_t port) {
        return qb::io::uri{"tcp://127.0.0.1:" + std::to_string(port)};
    };
    Completion seen;
    const auto note = [&seen](Secure &socket, std::error_code error) {
        ++seen.times;
        seen.open     = socket.is_open();
        seen.error    = error;
        seen.recorded = socket.tls_failure();
    };
    const auto plain = [&](Secure &&socket) {
        note(socket, {qb::io::socket::get_last_errno(), std::system_category()});
    };
    const auto typed = [&](Secure &&socket, std::error_code error) {
        note(socket, error);
    };
    const auto awaited = [&seen](auto &&op, bool engaged) {
        ++seen.times;
        seen.open  = engaged;
        seen.error = op.error();
    };
    const struct {
        const char                        *what;
        bool                               awaits, tells_the_error;
        std::function<void(std::uint16_t)> launch;
    } forms[] = {
        {"connect(), a completion that takes the socket", false, false,
         [&](std::uint16_t port) { tcp::connect<Secure>(knows_another(), remote(port), plain, 60s); }},
        {"connect(), one that takes the error", false, true,
         [&](std::uint16_t port) { tcp::connect<Secure>(knows_another(), remote(port), typed, 60s); }},
        {"connect(), a list of endpoints", false, true,
         [&](std::uint16_t port) {
             tcp::connect<Secure>(knows_another(), std::vector{qb::io::endpoint{"127.0.0.1", port}, qb::io::endpoint{"127.0.0.1", port}},
                                  "localhost", typed, 60s);
         }},
        {"starttls_connect()", false, true,
         [&](std::uint16_t port) { tcp::starttls_connect<Secure, UpgradeAtOnce>(knows_another(), remote(port), typed, 60s); }},
        {"co_await connect()", true, true,
         [&](std::uint16_t port) {
             qb::io::async::coro_scheduler().spawn([&, port]() -> qb::io::async::task<void> {
                 auto op     = tcp::connect<stcp>(remote(port), 60s);
                 auto socket = co_await op;
                 awaited(op, socket.has_value());
             });
         }},
        {"co_await connect_with_socket()", true, true,
         [&](std::uint16_t port) {
             qb::io::async::coro_scheduler().spawn([&, port]() -> qb::io::async::task<void> {
                 auto op     = tcp::connect_with_socket<stcp>(knows_another(), remote(port), 60s);
                 auto socket = co_await op;
                 awaited(op, socket.has_value());
             });
         }},
        {"co_await starttls_connect()", true, true, [&](std::uint16_t port) {
             qb::io::async::coro_scheduler().spawn([&, port]() -> qb::io::async::task<void> {
                 auto op     = tcp::starttls_connect<stcp, UpgradeAtOnce>(remote(port), 60s);
                 auto socket = co_await op;
                 awaited(op, socket.has_value());
             });
         }},
    };
    for (const auto &form : forms)
        for (const int version : {TLS1_2_VERSION, TLS1_3_VERSION}) {
            SCOPED_TRACE(std::string(form.what) + (version == TLS1_2_VERSION ? ", TLS 1.2" : ", TLS 1.3"));
            seen = Completion{};
            TlsServer server{serving(version)};
            form.launch(server.port);
            if (form.awaits) // the coroutine starts on the loop
                qb::io::async::run(EVRUN_NOWAIT);
            ASSERT_NO_FATAL_FAILURE(server.take());
            ASSERT_TRUE(pump_while_not([&] {
                static_cast<void>(server.sent_its_flight());
                return seen.times != 0;
            }));
            EXPECT_EQ(closing(), 1u) << "the server is still there: the loop closes the descriptor after it";
            ASSERT_NO_FATAL_FAILURE(until_told(server));
            EXPECT_EQ(server.told.reason, SSL_R_TLSV1_ALERT_UNKNOWN_CA)
                << "its " << server.told.call << " failed with error " << server.told.error;
            server.socket.close();
            EXPECT_TRUE(pump_while_not([&] { return closing() == 0u; })) << "the server closed: the descriptor must close";

            EXPECT_EQ(seen.times, 1);
            EXPECT_FALSE(seen.open);
            if (form.tells_the_error) {
                EXPECT_EQ(reason_of(seen.error), SSL_R_CERTIFICATE_VERIFY_FAILED) << seen.error.message();
            } else {
                EXPECT_EQ(seen.error.value(), qb::io::ssl::failure_marker);
            }
            if (!form.awaits) {
                EXPECT_EQ(reason_of(seen.recorded), SSL_R_CERTIFICATE_VERIFY_FAILED) << seen.recorded.message();
            }
        }
}

// After the handshake: an octet of the stream that is no record of the session ends it, with an alert the peer is told,
// whichever side meets it and whatever was behind it.
TEST_F(TlsRefusedHandshake, APeerIsToldOfAnErrorAfterTheHandshake) {
    const struct {
        const char *what;
        End::shape  shape;
        bool        serves;
        bool        lingers;
    } ends[] = {
        {"a server's session", End::shape::session, true, true},
        {"a server's standalone object", End::shape::standalone, true, true},
        {"a server's object that only reads", End::shape::reader, true, true},
        {"a client's standalone object", End::shape::standalone, false, true},
        {"a client's object that only reads", End::shape::reader, false, true},
        {"a server's session, no linger", End::shape::session, true, false},
        {"a client's standalone object, no linger", End::shape::standalone, false, false},
    };
    for (const auto &side : ends)
        for (const int version : {TLS1_2_VERSION, TLS1_3_VERSION}) {
            SCOPED_TRACE(std::string(side.what) + (version == TLS1_2_VERSION ? ", TLS 1.2" : ", TLS 1.3"));
            state = State{};
            if (!side.lingers)
                state.linger = qb::duration::zero();
            End       serving_end{side.serves ? side.shape : End::shape::reader, serving(version)};
            End       client_end{side.shape};
            TlsServer server{serving(version)};
            TlsClient client{anonymous()};
            Driven   &peer = side.serves ? static_cast<Driven &>(client) : server;
            ASSERT_NO_FATAL_FAILURE(client.open(side.serves ? serving_end.port : server.port));
            if (side.serves) {
                ASSERT_NO_FATAL_FAILURE(serving_end.take());
            } else {
                ASSERT_NO_FATAL_FAILURE(server.take());
                const auto deadline = steady::now() + kHangBound;
                while (client.written() == 0) { // its first message is said: the object goes on from there
                    ASSERT_LT(steady::now(), deadline);
                    ASSERT_FALSE(client.step());
                    std::this_thread::sleep_for(1ms);
                }
                client_end.give(std::move(client.socket));
            }
            ASSERT_NO_FATAL_FAILURE(complete_the_handshake(peer));
            ASSERT_EQ(state.ended, 0);
            ASSERT_NO_FATAL_FAILURE(peer.say_what_is_no_record_of_the_session());
            ASSERT_NO_FATAL_FAILURE(waits_at(state.handle, peer.noise));

            ASSERT_TRUE(pump_while_not([&] { return state.ended == 1; })); // looked at after the very pass that met it
            EXPECT_EQ(state.reason, SSL_R_DECRYPTION_FAILED_OR_BAD_RECORD_MAC);
            EXPECT_TRUE(state.open);
            EXPECT_EQ(state.destroyed, side.shape == End::shape::session ? 1 : 0);
            EXPECT_EQ(closing(), side.lingers ? 1u : 0u);
            if (!side.lingers) {
                EXPECT_FALSE(descriptor_open(state.handle));
                continue;
            }
            ASSERT_NO_FATAL_FAILURE(until_told(peer));
            EXPECT_EQ(peer.told.reason, SSL_R_SSLV3_ALERT_BAD_RECORD_MAC)
                << "its " << peer.told.call << " failed with error " << peer.told.error;
            peer.socket.close();
            EXPECT_TRUE(pump_while_not([&] { return closing() == 0u; })) << "the peer closed: the descriptor must close";
            EXPECT_FALSE(descriptor_open(state.handle));
        }
}

// This side had ended its stream when it met the error: its close_notify was its last word, no alert follows it, and
// nothing is held for one.
TEST_F(TlsRefusedHandshake, AnErrorAfterThisSideEndedItsStreamHoldsNothing) {
    End       end{End::shape::standalone, server_leaf.context()};
    TlsClient client{anonymous()};
    ASSERT_NO_FATAL_FAILURE(client.open(end.port));
    ASSERT_NO_FATAL_FAILURE(end.take());
    ASSERT_NO_FATAL_FAILURE(complete_the_handshake(client));
    ASSERT_EQ(SSL_shutdown(state.ssl), 0) << "the alert is sent, the client's not awaited";
    ASSERT_NO_FATAL_FAILURE(client.say_what_is_no_record_of_the_session());
    ASSERT_NO_FATAL_FAILURE(waits_at(state.handle, client.noise));
    ASSERT_TRUE(pump_while_not([&] { return state.ended == 1; }));
    EXPECT_EQ(state.reason, SSL_R_DECRYPTION_FAILED_OR_BAD_RECORD_MAC);
    EXPECT_EQ(closing(), 0u);
    EXPECT_FALSE(descriptor_open(state.handle));
}

// The loop holds as many closes as it can. One more ends one of them: the oldest that ended by an alert, whose peer has one
// reason to read, before any whose peer waits for its last octets; the oldest of all when none did.
TEST_F(TlsRefusedHandshake, ARefusalGoesBeforeAnOrdinaryCloseWhenTheLoopHoldsItsMost) {
    const std::size_t                       cap = qb::io::async::detail::closing_sockets_cap();
    End                                     end{End::shape::session, server_leaf.context().min_version(qb::io::ssl::TlsVersion::v1_3)};
    const auto                              old = anonymous().max_version(qb::io::ssl::TlsVersion::v1_2);
    std::vector<std::unique_ptr<TlsClient>> clients;
    qb::io::tcp::listener                   listener;
    std::vector<std::unique_ptr<qb::io::tcp::socket>> peers;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto refused = [&](::socket_type &handle) {
        const int before = state.ended;
        clients.push_back(std::make_unique<TlsClient>(old));
        ASSERT_NO_FATAL_FAILURE(clients.back()->open(end.port));
        ASSERT_NO_FATAL_FAILURE(end.take());
        handle = state.handle;
        ASSERT_TRUE(pump_while_not([&] {
            if (clients.back()->written() == 0) // its first message, and nothing read
                static_cast<void>(clients.back()->step());
            return state.ended == before + 1;
        }));
    };
    const auto ordinary = [&](::socket_type &handle) {
        peers.push_back(std::make_unique<qb::io::tcp::socket>());
        ASSERT_EQ(peers.back()->connect_v4("127.0.0.1", listener.local_endpoint().port()), 0);
        qb::io::tcp::socket accepted;
        ASSERT_EQ(listener.accept(accepted), 0);
        handle = accepted.native_handle();
        qb::io::async::detail::close_after_peer(accepted.release_handle(), 60s);
    };
    // Each look is taken before another descriptor is opened: the system hands a freed number out again.
    ::socket_type first{}, second{}, one{}, two{}, last{};
    ASSERT_NO_FATAL_FAILURE(ordinary(first));
    ASSERT_NO_FATAL_FAILURE(ordinary(second));
    ASSERT_NO_FATAL_FAILURE(refused(one));
    ASSERT_NO_FATAL_FAILURE(refused(two));
    while (closing() < cap)
        ASSERT_NO_FATAL_FAILURE(ordinary(last));

    ASSERT_NO_FATAL_FAILURE(ordinary(last));
    EXPECT_EQ(closing(), cap);
    EXPECT_FALSE(descriptor_open(one)) << "the oldest refusal goes first";
    EXPECT_TRUE(descriptor_open(first) && descriptor_open(second) && descriptor_open(two) && descriptor_open(last));

    ::socket_type three{}, four{};
    ASSERT_NO_FATAL_FAILURE(refused(three));
    EXPECT_EQ(closing(), cap);
    EXPECT_FALSE(descriptor_open(two)) << "a refusal takes the place of a refusal";
    EXPECT_TRUE(descriptor_open(first) && descriptor_open(second) && descriptor_open(three));

    ASSERT_NO_FATAL_FAILURE(ordinary(last));
    EXPECT_EQ(closing(), cap);
    EXPECT_FALSE(descriptor_open(three)) << "the last refusal goes";
    EXPECT_TRUE(descriptor_open(first) && descriptor_open(second) && descriptor_open(last));

    ASSERT_NO_FATAL_FAILURE(ordinary(last));
    EXPECT_EQ(closing(), cap);
    EXPECT_FALSE(descriptor_open(first)) << "no refusal is left: the oldest goes";
    EXPECT_TRUE(descriptor_open(second) && descriptor_open(last));

    ASSERT_NO_FATAL_FAILURE(refused(four));
    EXPECT_EQ(closing(), cap);
    EXPECT_FALSE(descriptor_open(second)) << "no refusal is held: the oldest goes";
    EXPECT_TRUE(descriptor_open(four));

    peers.clear();
    clients.clear();
    EXPECT_TRUE(pump_while_not([] { return closing() == 0u; }));
}

// A program that drives its sockets itself, no io object and no loop pass: the call that meets the error returns, the socket
// still its own, and the peer reads the alert, then the end of the stream, before the program closes.
TEST_F(TlsRefusedHandshake, ASocketDrivenByHandLetsItsPeerReadTheError) {
    const struct {
        const char *what;
        int         version;
        bool        serves;
        bool        writes; // a TLS 1.2 client that renegotiates: its write reads the server's answer first
    } rows[] = {
        {"a server's read, TLS 1.2", TLS1_2_VERSION, true, false},  {"a server's read, TLS 1.3", TLS1_3_VERSION, true, false},
        {"a client's read, TLS 1.2", TLS1_2_VERSION, false, false}, {"a client's read, TLS 1.3", TLS1_3_VERSION, false, false},
        {"a client's write, TLS 1.2", TLS1_2_VERSION, false, true},
    };
    for (const auto &row : rows) {
        SCOPED_TRACE(row.what);
        TlsServer server{serving(row.version)};
        TlsClient client{anonymous()};
        ASSERT_NO_FATAL_FAILURE(client.open(server.port));
        ASSERT_NO_FATAL_FAILURE(server.take());
        const auto deadline = steady::now() + kHangBound;
        while (!client.socket.handshake_complete() || !server.socket.handshake_complete()) {
            ASSERT_LT(steady::now(), deadline);
            static_cast<void>(client.step());
            static_cast<void>(server.step());
            std::this_thread::sleep_for(1ms);
        }
        Driven &side = row.serves ? static_cast<Driven &>(server) : client;
        Driven &peer = row.serves ? static_cast<Driven &>(client) : server;
        ASSERT_NO_FATAL_FAILURE(peer.say_what_is_no_record_of_the_session());
        ASSERT_NO_FATAL_FAILURE(waits_at(side.socket.native_handle(), peer.noise));
        if (row.writes) {
            ASSERT_EQ(SSL_renegotiate(side.socket.ssl_handle()), 1);
        }
        while (side.told.call == "nothing") {
            ASSERT_LT(steady::now(), deadline);
            if (row.writes)
                side.send("said while it renegotiates");
            else
                side.read();
        }
        EXPECT_EQ(side.told.call, row.writes ? "write" : "read");
        EXPECT_EQ(side.told.reason, SSL_R_DECRYPTION_FAILED_OR_BAD_RECORD_MAC) << "error " << side.told.error;
        EXPECT_TRUE(side.socket.is_open()) << "the socket is the program's to close";
        EXPECT_EQ(closing(), 0u);

        while (peer.told.call == "nothing") {
            ASSERT_LT(steady::now(), deadline);
            peer.read();
        }
        EXPECT_EQ(peer.told.reason, SSL_R_SSLV3_ALERT_BAD_RECORD_MAC) << "its " << peer.told.call << " failed with error " << peer.told.error;
        char octet = 0;
        int  got   = -1;
        while ((got = static_cast<int>(::recv(peer.socket.native_handle(), &octet, 1, 0))) != 0 && steady::now() < deadline)
            std::this_thread::sleep_for(1ms);
        ASSERT_EQ(got, 0) << "the end of the stream follows the alert";
    }
}

// A client that connects by a blocking call, on a thread with no loop: the refusal returns at once, builds no loop, and the
// server is told why although the thread has not closed its socket.
TEST_F(TlsRefusedHandshake, ABlockingConnectThatRefusesTheServerWaitsForNothing) {
    const generated_identity stranger{"qb-stranger-authority", nullptr, generated_identity::role::authority};
    ASSERT_TRUE(stranger.ok());
    for (const int version : {TLS1_2_VERSION, TLS1_3_VERSION}) {
        SCOPED_TRACE(version == TLS1_2_VERSION ? "TLS 1.2" : "TLS 1.3");
        TlsServer server{serving(version)};
        struct Seen {
            int         status = 0;
            int         error  = 0;
            int         reason = 0;
            bool        open   = false;
            std::size_t held   = 99;
            bool        a_loop = true;
        };
        std::promise<Seen> refused;
        std::promise<void> the_server_was_told;
        auto               seen = refused.get_future();
        std::thread        connects([&, told = the_server_was_told.get_future()] {
            Seen                     what;
            qb::io::tcp::ssl::socket socket{Context::client().trust(stranger.cert())};
            what.status = socket.connect(qb::io::endpoint{"127.0.0.1", server.port}, "localhost");
            what.error  = qb::io::socket::get_last_errno();
            what.reason = reason_of(socket.tls_failure());
            what.open   = socket.is_open();
            what.held   = closing();
            what.a_loop = qb::io::async::detail::thread_loop().raw != nullptr;
            refused.set_value(what);
            told.wait();
        });
        server.take();
        const auto deadline = steady::now() + kHangBound;
        while (server.socket.is_open() && !server.sent_its_flight() && server.told.call == "nothing" && steady::now() < deadline)
            std::this_thread::sleep_for(1ms);
        const bool returned = seen.wait_for(kHangBound) == std::future_status::ready; // the server says nothing more
        EXPECT_TRUE(returned);
        while (server.socket.is_open() && server.told.call == "nothing" && steady::now() < deadline) {
            static_cast<void>(server.step());
            std::this_thread::sleep_for(1ms);
        }
        const Told told = server.told;
        if (!returned)
            server.socket.close();
        the_server_was_told.set_value();
        connects.join();
        ASSERT_TRUE(returned);
        const Seen what = seen.get();
        EXPECT_EQ(what.status, -1);
        EXPECT_EQ(what.error, qb::io::ssl::failure_marker);
        EXPECT_EQ(what.reason, SSL_R_CERTIFICATE_VERIFY_FAILED);
        EXPECT_TRUE(what.open) << "the socket is the thread's to close";
        EXPECT_EQ(what.held, 0u);
        EXPECT_FALSE(what.a_loop) << "a refusal built an event loop for a thread that runs none";
        EXPECT_EQ(told.reason, SSL_R_TLSV1_ALERT_UNKNOWN_CA) << "its " << told.call << " failed with error " << told.error;
    }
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
            static_cast<void>(socket.set_nonblocking(false));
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
        const std::string request = version == TLS1_3_VERSION ? "a request sent at once" : "";
        while (client.told.call == "nothing" && client.sent() < request.size() && steady::now() < deadline)
            client.send(request);
        const std::size_t sent     = client.sent();
        const bool        returned = seen.wait_for(kHangBound) == std::future_status::ready;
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
        EXPECT_EQ(sent, request.size());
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

// The system keeps the socket blocking: the side that ends the connection reads nothing, for a read could wait for a peer
// that sends nothing more. The call returns, what the peer had sent stays unread, and the peer is told why.
TEST_F(TlsRefusedHandshake, ASocketTheSystemKeepsBlockingIsNotRead) {
    const generated_identity stranger{"qb-stranger-authority", nullptr, generated_identity::role::authority};
    ASSERT_TRUE(stranger.ok());
    const struct {
        const char *what;
        int         version;
        bool        serves;    // the side that ends the connection
        bool        completes; // the handshake: the error comes after it
        int         says, told;
    } rows[] = {
        {"a server's step, TLS 1.2", TLS1_2_VERSION, true, false, SSL_R_PEER_DID_NOT_RETURN_A_CERTIFICATE, SSL_R_SSLV3_ALERT_HANDSHAKE_FAILURE},
        {"a server's step, TLS 1.3", TLS1_3_VERSION, true, false, SSL_R_PEER_DID_NOT_RETURN_A_CERTIFICATE,
         SSL_R_TLSV13_ALERT_CERTIFICATE_REQUIRED},
        {"a client's step, TLS 1.2", TLS1_2_VERSION, false, false, SSL_R_CERTIFICATE_VERIFY_FAILED, SSL_R_TLSV1_ALERT_UNKNOWN_CA},
        {"a client's step, TLS 1.3", TLS1_3_VERSION, false, false, SSL_R_CERTIFICATE_VERIFY_FAILED, SSL_R_TLSV1_ALERT_UNKNOWN_CA},
        {"a server's read, TLS 1.2", TLS1_2_VERSION, true, true, SSL_R_DECRYPTION_FAILED_OR_BAD_RECORD_MAC, SSL_R_SSLV3_ALERT_BAD_RECORD_MAC},
        {"a client's read, TLS 1.3", TLS1_3_VERSION, false, true, SSL_R_DECRYPTION_FAILED_OR_BAD_RECORD_MAC, SSL_R_SSLV3_ALERT_BAD_RECORD_MAC},
    };
    for (const auto &row : rows) {
        SCOPED_TRACE(row.what);
        auto context = row.serves && !row.completes ? demanding() : server_leaf.context();
        ASSERT_EQ(SSL_CTX_set_max_proto_version(context.native(), row.version), 1);
        TlsServer server{std::move(context)};
        TlsClient client{row.serves || row.completes ? anonymous() : Context::client().trust(stranger.cert())};
        ASSERT_NO_FATAL_FAILURE(bring_the_server_to_judgement(server, client));
        Driven    &side     = row.serves ? static_cast<Driven &>(server) : client;
        Driven    &peer     = row.serves ? static_cast<Driven &>(client) : server;
        const auto deadline = steady::now() + kHangBound;
        if (row.completes) {
            while (!client.socket.handshake_complete() || !server.socket.handshake_complete()) {
                ASSERT_LT(steady::now(), deadline);
                static_cast<void>(client.step());
                static_cast<void>(server.step());
                std::this_thread::sleep_for(1ms);
            }
            ASSERT_NO_FATAL_FAILURE(peer.say_what_is_no_record_of_the_session());
        } else if (row.serves) {
            while (!client.sent_its_side()) {
                ASSERT_LT(steady::now(), deadline);
                std::this_thread::sleep_for(1ms);
            }
            if (row.version == TLS1_3_VERSION) {
                ASSERT_NO_FATAL_FAILURE(request_at_once(client, "a request sent at once"));
            }
        }
        const auto unread_by_the_session = [&] {
            return peer.written() + peer.noise - BIO_number_read(SSL_get_rbio(side.socket.ssl_handle()));
        };
        const auto handle = side.socket.native_handle();
        ASSERT_NO_FATAL_FAILURE(waits_at(handle, unread_by_the_session()));
        ASSERT_EQ(side.socket.set_nonblocking(false), 0);

        auto       asked    = std::async(std::launch::async, [&] {
            const modes_kept kept;
            if (row.completes)
                side.read();
            else
                static_cast<void>(side.step());
            return modes_kept::asked;
        });
        const bool returned = asked.wait_for(kHangBound) == std::future_status::ready;
        if (!returned)
            peer.socket.close(); // what the read waits for
        EXPECT_GT(asked.get(), 0) << "the mode was not asked for: the case proves nothing";
        ASSERT_TRUE(returned) << "it waits for a peer that sends nothing more";
        EXPECT_EQ(side.told.reason, row.says) << "its " << side.told.call << " failed with error " << side.told.error;
        EXPECT_TRUE(side.socket.is_open()) << "the socket is the program's to close";
        ASSERT_GT(unread_by_the_session(), 0u) << "the session read all of it: the case proves nothing";
        EXPECT_EQ(unread(handle), unread_by_the_session()) << "the call read beside its session";
        ASSERT_NO_FATAL_FAILURE(until_told(peer));
        EXPECT_EQ(peer.told.reason, row.told) << "its " << peer.told.call << " failed with error " << peer.told.error;
    }
}

// ...nor by the loop, where no read can say that it does not wait (Windows): the descriptor is closed at once. Elsewhere the
// loop's reads never wait, whatever the mode, and it is closed after its peer.
TEST_F(TlsRefusedHandshake, ADescriptorTheSystemKeepsBlockingNeverHoldsTheLoop) {
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    qb::io::tcp::socket peer, accepted;
    ASSERT_EQ(peer.connect_v4("127.0.0.1", listener.local_endpoint().port()), 0);
    ASSERT_EQ(listener.accept(accepted), 0);
    ASSERT_EQ(accepted.set_nonblocking(false), 0);
    const auto         handle = accepted.release_handle();
    std::promise<void> call;
    auto               let_go = std::async(std::launch::async, [&peer, returned = call.get_future()] {
        if (returned.wait_for(kHangBound) == std::future_status::ready)
            return false;
        peer.close(); // what the read waits for
        return true;
    });
    int                asked  = 0;
    {
        const modes_kept kept;
        qb::io::async::detail::close_after_peer(handle, 60s);
        asked = modes_kept::asked;
    }
    call.set_value();
    EXPECT_FALSE(let_go.get()) << "the loop waited in a read";
    EXPECT_GT(asked, 0) << "the mode was not asked for: the case proves nothing";
#if defined(_WIN32)
    EXPECT_EQ(closing(), 0u);
    EXPECT_FALSE(descriptor_open(handle));
#else
    EXPECT_EQ(closing(), 1u);
    EXPECT_TRUE(descriptor_open(handle));
#endif
    peer.close();
    EXPECT_TRUE(pump_while_not([] { return closing() == 0u; }));
}
