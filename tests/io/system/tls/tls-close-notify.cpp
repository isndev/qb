/**
 * @file qb/tests/io/system/tls/tls-close-notify.cpp
 * @brief A TLS connection this side ends tells its peer so -- one `close_notify` alert before the TCP FIN, never
 *        awaited -- and what a raw OpenSSL peer reads of it (Huly QB-1270).
 *
 * TLS has its own end of stream: the `close_notify` alert. A peer that reads the TCP FIN without it cannot tell a
 * stream its sender ended from one something cut, and OpenSSL 3 reports it as an error (`SSL_ERROR_SSL`,
 * `SSL_R_UNEXPECTED_EOF_WHILE_READING`). qb sent none until 3.4: every connection it ended read as truncated.
 *
 * The peer here is OpenSSL alone -- an `SSL` object over a plain TCP socket, driven by the test: what it reads is
 * what a browser, curl, nginx or any OpenSSL program reads. Each case ends a connection one way and asserts how the
 * stream ended for the peer: the last bytes, then `SSL_ERROR_ZERO_RETURN` (the alert), then the FIN and nothing else.
 *
 * - **Sent**: a standalone object's `disconnect()`, `disconnect_now()` and `close_after_deliver()`; a server session
 *   that ends its connection, handed to the loop or lingering through `close_after_deliver()` (the alert follows the
 *   delivered bytes and precedes the half-close); an object, or a stream, closed or destroyed while connected with
 *   nothing left to write; `ssl::socket::disconnect()` called directly; a close "at once" -- a linger of zero, a size
 *   guard -- whose output was written; the answer to a peer that ended the session with its own `close_notify`
 *   (RFC 8446 6.1), by a client, a session, an `input<>` object or session, or the socket alone.
 * - **Not sent**: before the handshake completed; after the peer's bare EOF, a fatal error, or a reset -- nothing is
 *   even written into a reset connection; when this side drops output it had queued, whoever ended the connection --
 *   that stream IS cut, and saying otherwise would tell the peer a truncated reply is whole: a stream closed or
 *   destroyed with output queued, a session extracted with output queued (its stream marked cut: the next owner's
 *   close says nothing either); after `quiet_shutdown()`; in OpenSSL's own quiet-shutdown mode.
 * - **Never in the way**: one call, no wait -- a socket that cannot take the alert is closed without it, a blocking
 *   socket included; nothing is left in the thread's OpenSSL error queue; no SIGPIPE is raised.
 * - **Sessions stay resumable**: a session saved from a connection resumes after that connection is closed, by this
 *   side or by its peer -- OpenSSL discards the session of an `SSL` object freed without its shutdown state set,
 *   which is what every qb close did since the `SSL_shutdown()` call was dropped.
 * - **The loop still closes after the peer**: what the peer answers -- its own `close_notify`, late records -- is
 *   read and dropped as bytes, and its EOF ends the close at once.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup IO
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>
#if !defined(_WIN32)
#include <sys/socket.h>
#include <unistd.h>
#endif

#if !defined(_WIN32)
#include <poll.h>
#endif

#include <gtest/gtest.h>

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/proverr.h>
#include <openssl/storeerr.h>

#include <qb/io/async.h>
#include <qb/io/async/coroutine.h>
#include <qb/io/async/lingering_close.h>
#include <qb/io/async/tcp/connector.h>
#include <qb/io/crypto.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>
#include <qb/io/tcp/ssl/error.h>
#include <qb/io/tcp/ssl/listener.h>
#include <qb/io/tcp/ssl/socket.h>
#include <qb/io/transport/stcp.h>
#include <qb/system/allocator/pipe.h>

#include "../../shared/wrapped_tls_socket.h"
#include "../../shared/close_after_peer_support.h"
#include "../../shared/coroutine_test_support.h"
#include "../../shared/socket_modes.h"
#include "../../shared/ssl_fixtures.h"
#include "../../shared/tls_wrapping_bio.h"
#include "../../shared/unix_socket_path.h"

using namespace std::chrono_literals;

namespace tls_close_notify_test {

using namespace qb::io::test::close_after_peer;

/// How long a wait for what a peer's act ends lasts at most: half the 20 s a linger is given here, so that what ends at that
/// bound alone, deaf to its peer, does not pass for it; no wait that is met comes near it.
constexpr std::chrono::milliseconds kWithinTheLinger{10000};

/// How a TLS stream ended for the raw OpenSSL peer that read it.
struct TlsEnd {
    std::string   received;                      ///< The application octets read before the end.
    int           error        = SSL_ERROR_NONE; ///< `SSL_get_error()` of the read that ended it (`WANT_READ`: still open).
    unsigned long first_error  = 0;              ///< The first entry of the error queue at that read.
    std::size_t   octets_after = 0;              ///< What the TCP connection carried after the TLS end.
    bool          fin          = false;          ///< Whether the TCP connection then ended with a FIN.
    int           tcp_error    = 0;              ///< ...or with this socket error.

    [[nodiscard]] bool
    clean() const noexcept {
        return error == SSL_ERROR_ZERO_RETURN;
    }

    [[nodiscard]] bool
    unexpected_eof() const noexcept {
        return error == SSL_ERROR_SSL && ERR_GET_REASON(first_error) == SSL_R_UNEXPECTED_EOF_WHILE_READING;
    }

    /// The codes, spelled: "SSL_ERROR_SSL (1), reason 294: unexpected eof while reading; then 0 octets, FIN".
    [[nodiscard]] std::string
    text() const {
        std::string out;
        switch (error) {
            case SSL_ERROR_ZERO_RETURN:
                out = "SSL_ERROR_ZERO_RETURN";
                break;
            case SSL_ERROR_SSL:
                out = "SSL_ERROR_SSL";
                break;
            case SSL_ERROR_SYSCALL:
                out = "SSL_ERROR_SYSCALL";
                break;
            case SSL_ERROR_WANT_READ:
                out = "SSL_ERROR_WANT_READ (still open)";
                break;
            default:
                out = "SSL_get_error";
                break;
        }
        out += " (" + std::to_string(error) + ")";
        if (first_error != 0) {
            char reason[256] = {};
            ERR_error_string_n(first_error, reason, sizeof(reason));
            out += ", reason " + std::to_string(ERR_GET_REASON(first_error)) + ": " + reason;
        }
        out += "; " + std::to_string(received.size()) + " octets before, " + std::to_string(octets_after) + " after, ";
        out += fin ? "FIN" : tcp_error ? "socket error " + std::to_string(tcp_error) : "no FIN";
        return out;
    }
};

/// What a case's peer read, on the test's output: the codes the report quotes, per platform.
void
note(std::string_view what, TlsEnd const &end) {
    std::cout << "[   PEER   ] " << what << ": " << end.text() << '\n';
}

/// An OpenSSL context of the test's own, freed with it.
struct RawContext {
    SSL_CTX *ctx = nullptr;

    enum class role { server, client };

    explicit RawContext(role r, int max_version = 0) {
        ctx = SSL_CTX_new(r == role::server ? TLS_server_method() : TLS_client_method());
        if (!ctx)
            return;
        if (max_version != 0)
            SSL_CTX_set_max_proto_version(ctx, max_version);
        if (r == role::server) {
            const bool ok = SSL_CTX_use_certificate_file(ctx, qb::io::test::ssl_resource_path("cert.pem").c_str(), SSL_FILETYPE_PEM) == 1
                            && SSL_CTX_use_PrivateKey_file(ctx, qb::io::test::ssl_resource_path("key.pem").c_str(), SSL_FILETYPE_PEM) == 1;
            if (!ok) {
                SSL_CTX_free(ctx);
                ctx = nullptr;
            }
        }
    }

    RawContext(RawContext const &)            = delete;
    RawContext &operator=(RawContext const &) = delete;

    ~RawContext() {
        SSL_CTX_free(ctx);
    }
};

/**
 * @brief The peer: OpenSSL over a plain TCP socket, nothing of qb's TLS socket in between.
 * @details Non-blocking, pumped by the test's thread, which is also the loop's. Its reads are `SSL_read()` and
 *          `SSL_get_error()`: what any OpenSSL program sees of the connection qb ends.
 */
class RawPeer {
    RawContext::role _role;

public:
    qb::io::tcp::socket tcp;
    SSL                *ssl = nullptr;

    explicit RawPeer(RawContext const &context, RawContext::role r)
        : _role(r)
        , ssl(context.ctx ? SSL_new(context.ctx) : nullptr) {}

    RawPeer(RawPeer const &)            = delete;
    RawPeer &operator=(RawPeer const &) = delete;

    ~RawPeer() {
        SSL_free(ssl);
        tcp.close();
    }

    /// Once `tcp` is connected: non-blocking, and the `SSL` object reads and writes it.
    void
    attach() {
        ASSERT_NE(ssl, nullptr);
        ASSERT_EQ(tcp.set_nonblocking(true), 0);
        ASSERT_EQ(SSL_set_fd(ssl, static_cast<int>(tcp.native_handle())), 1);
        if (_role == RawContext::role::server)
            SSL_set_accept_state(ssl);
        else
            SSL_set_connect_state(ssl);
    }

    /// One step of the handshake: 1 complete, 0 waiting for the other end, -1 failed.
    [[nodiscard]] int
    handshake_step() {
        ERR_clear_error();
        const int ret = SSL_do_handshake(ssl);
        if (ret == 1)
            return 1;
        const int error = SSL_get_error(ssl, ret);
        return error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE ? 0 : -1;
    }

    /// Writes `what` whole, the loop running meanwhile.
    [[nodiscard]] bool
    write(std::string_view what, std::chrono::milliseconds budget = kWithinTheLinger) {
        const auto  deadline = steady::now() + budget;
        std::size_t sent     = 0;
        while (sent < what.size() && steady::now() < deadline) {
            ERR_clear_error();
            const int n = SSL_write(ssl, what.data() + sent, static_cast<int>(what.size() - sent));
            if (n > 0) {
                sent += static_cast<std::size_t>(n);
                continue;
            }
            const int error = SSL_get_error(ssl, n);
            if (error != SSL_ERROR_WANT_READ && error != SSL_ERROR_WANT_WRITE)
                return false;
            qb::io::async::run(EVRUN_NOWAIT);
            std::this_thread::sleep_for(1ms);
        }
        return sent == what.size();
    }

    /// This end's own `close_notify`, once: what an OpenSSL peer answers ours with.
    int
    close_notify() {
        ERR_clear_error();
        return SSL_shutdown(ssl);
    }

    /**
     * @brief Reads the stream to its end: the application octets, how TLS ended, then what TCP still carried.
     * @param stop_at When not zero, returns once that many octets are read and the stream is still open.
     */
    [[nodiscard]] TlsEnd
    read_to_end(std::chrono::milliseconds budget = kWithinTheLinger, std::size_t stop_at = 0) {
        TlsEnd     out;
        const auto deadline = steady::now() + budget;
        char       buffer[16384];
        for (;;) {
            qb::io::async::run(EVRUN_NOWAIT);
            ERR_clear_error();
            const int n      = SSL_read(ssl, buffer, static_cast<int>(sizeof(buffer)));
            const int system = n > 0 ? 0 : qb::io::socket::get_last_errno(); // before anything else replaces it
            if (n > 0) {
                out.received.append(buffer, static_cast<std::size_t>(n));
                if (stop_at != 0 && out.received.size() >= stop_at) {
                    out.error = SSL_ERROR_WANT_READ;
                    return out;
                }
                continue;
            }
            out.error = SSL_get_error(ssl, n);
            if (out.error != SSL_ERROR_WANT_READ && out.error != SSL_ERROR_WANT_WRITE) {
                out.first_error = ERR_peek_error();
                if (out.error == SSL_ERROR_SYSCALL && system != 0) { // the connection was reset: that is its whole end
                    out.tcp_error = system;
                    return out;
                }
                break;
            }
            out.error = SSL_ERROR_WANT_READ;
            if (steady::now() >= deadline)
                return out;
            std::this_thread::sleep_for(1ms);
        }
        // The TLS stream is over. What the TCP connection still carries is read raw: after one close_notify, the FIN.
        for (;;) {
            qb::io::async::run(EVRUN_NOWAIT);
            const int n = qb::io::socket::recv(tcp.native_handle(), buffer, static_cast<int>(sizeof(buffer)));
            if (n > 0) {
                out.octets_after += static_cast<std::size_t>(n);
                continue;
            }
            if (n == 0) {
                out.fin = true;
                break;
            }
            const int error = qb::io::socket::get_last_errno();
            if (!qb::io::socket::not_recv_error(error)) {
                out.tcp_error = error;
                break;
            }
            if (steady::now() >= deadline)
                break;
            std::this_thread::sleep_for(1ms);
        }
        return out;
    }
};

/// Sends until the socket takes nothing more, down to the octet: not even an alert fits. Returns what it took.
std::size_t
fill(::socket_type socket) {
    const std::string chunk(std::size_t{64} << 10, 'f');
    std::size_t       sent = 0;
    for (;;) {
        const int n = qb::io::socket::send(socket, chunk.data(), static_cast<int>(chunk.size()));
        if (n <= 0)
            break;
        sent += static_cast<std::size_t>(n);
    }
    for (;;) {
        const int n = qb::io::socket::send(socket, chunk.data(), 1);
        if (n <= 0)
            break;
        sent += static_cast<std::size_t>(n);
    }
    return sent;
}

/// Whether `socket` holds input nobody has read yet, as the system reports it now: what the peer sent has ARRIVED.
/// A wait on it replaces a sleep "long enough" for the peer's octets to be in the socket -- loopback delivers them in
/// the sender's call on Linux, and after it on macOS, by a thread of the kernel's own.
bool
input_waiting(::socket_type socket) {
#if defined(_WIN32)
    WSAPOLLFD p{};
    p.fd     = socket;
    p.events = POLLRDNORM;
    return ::WSAPoll(&p, 1, 0) == 1 && (p.revents & POLLRDNORM) != 0;
#else
    pollfd p{};
    p.fd     = socket;
    p.events = POLLIN;
    return ::poll(&p, 1, 0) == 1 && (p.revents & POLLIN) != 0;
#endif
}

/// Waits, WITHOUT a loop pass, until `socket` holds input nobody has read (`input_waiting()`), five seconds at most.
[[nodiscard]] bool
wait_for_input(::socket_type socket) {
    const auto deadline = steady::now() + kWithinTheLinger;
    while (!input_waiting(socket) && steady::now() < deadline)
        std::this_thread::sleep_for(1ms);
    return input_waiting(socket);
}

/// `ssl::socket::mark_cut()`, where the tree has it.
template <typename Socket>
bool
mark_cut(Socket &socket) {
    if constexpr (requires { socket.mark_cut(); }) {
        socket.mark_cut();
        return true;
    } else {
        return false;
    }
}

/// `ssl::socket::close_notify()`, where the tree has it: the witness builds against a tree that sends none.
template <typename Socket>
bool
send_close_notify(Socket &socket) {
    if constexpr (requires { socket.close_notify(); }) {
        return socket.close_notify();
    } else {
        ADD_FAILURE() << "this tree's ssl::socket has no close_notify()";
        return false;
    }
}

/// `ssl::socket::quiet_shutdown()`, likewise.
template <typename Socket>
void
end_quietly(Socket &socket) {
    if constexpr (requires { socket.quiet_shutdown(); })
        socket.quiet_shutdown();
    else
        ADD_FAILURE() << "this tree's ssl::socket has no quiet_shutdown()";
}

/// A standalone TLS client.
class TlsClient : public qb::io::use<TlsClient>::tcp::ssl::client<> {
public:
    using Protocol = qb::protocol::text::command<TlsClient>;

    std::size_t     disconnected_events = 0;
    std::size_t     messages            = 0;
    int             reason              = -99;
    int             system_error        = -99;
    std::error_code code;    ///< What the end told as its error, whole: its value and its category.
    std::string     message; ///< What the end told in `message`.
    std::string     last;

    std::function<void(TlsClient &)> disconnected_hook; ///< Runs at the end of on(event::disconnected&&).

    void
    on(Protocol::message &&message) {
        ++messages;
        last = message.text;
    }

    void
    on(qb::io::async::event::disconnected &&event) {
        ++disconnected_events;
        reason       = event.reason;
        system_error = event.error_code.value();
        code         = event.error_code;
        message      = event.message;
        if (disconnected_hook)
            disconnected_hook(*this);
    }

    void
    drop_now() {
        this->disconnect_now();
    }

    /// The object made ready for its next connection, as a reconnecting client is.
    void
    reset_for_reuse() {
        this->reset_io_state();
    }

    /// The object's own `system_error()`: what it kept as the error of the call that ended it.
    [[nodiscard]] int
    system_error_of() const noexcept {
        return static_cast<base_io_t const &>(*this).system_error();
    }

    /// What the object still has queued: zero once everything published was handed to TLS.
    [[nodiscard]] std::size_t
    queued() noexcept {
        return this->out().size();
    }
};

// What the session under test saw and left: one session per case.
struct State {
    int                destroyed    = 0;
    int                disconnected = 0;
    steady::time_point destroyed_at{};
    ::socket_type      handle           = qb::io::invalid_socket;
    qb::duration       linger           = 20s;   ///< Long: a session that ends at once did not wait for its bound.
    bool               clear_in_hook    = false; ///< on(event::disconnected&&) empties the session's output queue.
    bool               queue_in_hook    = false; ///< ...or queues output nobody will write.
    std::size_t        held             = 0;     ///< What a session asked to "hold" had queued when it returned.
    bool               clear_on_extract = false; ///< on(event::extracted&&) empties the session's output queue.
    bool               queue_on_extract = false; ///< ...or queues output the session will never write.
    int                extracted        = 0;
    std::size_t        max_message_size = 0;
    int                told_reason      = -99;        ///< What the session's end told: its reason...
    int                told_error       = -1;         ///< ...and its error.
    int                eos              = 0;          ///< `event::eos` told to the session.
    int                recorded         = 0;          ///< What its transport recorded as a TLS failure: `tls_failure().value()`.
    std::error_code    told_code;                     ///< What its end told as its error, whole.
    std::string        told_message;                  ///< ...and as its `message`.
    bool               ignore_unexpected_eof = false; ///< The session's SSL object sets SSL_OP_IGNORE_UNEXPECTED_EOF.
    bool               suspend_certificate   = false; ///< The session's certificate callback suspends its handshake.
    bool               hooked                = false; ///< The server's hook found the session's SSL object.
};
State *g_state = nullptr;

/// What the "cut" command queues: more than one TLS record, so the one write a disconnect() grants leaves the rest.
inline constexpr std::size_t CUT = std::size_t{64} << 10;

class TlsServer;

class TlsSession : public qb::io::use<TlsSession>::tcp::ssl::client<TlsServer> {
public:
    using Protocol = qb::protocol::text::command<TlsSession>;

    explicit TlsSession(IOServer &server)
        : client(server) {}

    ~TlsSession() {
        ++g_state->destroyed;
        g_state->destroyed_at = steady::now();
    }

    void
    on(Protocol::message &&message) {
        if (message.text == "bye") { // says its last bytes and ends the connection, everything written
            *this << LAST;
            disconnect();
        } else if (message.text == "cad") { // the lingering close: deliver, tell the peer, wait for it
            *this << LAST;
            close_after_deliver();
        } else if (message.text == "line") { // a reply a qb client frames, then the lingering close
            *this << LAST << '\n';
            close_after_deliver();
        } else if (message.text == "now") { // at once, by decision: no wait for the peer
            set_linger(qb::duration::zero());
            *this << LAST;
            disconnect();
        } else if (message.text == "hold") { // queues more than one pass writes, and stays connected
            publish(std::string(CUT, 'c'));
            g_state->held = this->out().size();
        } else if (message.text == "cut") { // ends with output still queued: it is dropped
            publish(std::string(CUT, 'c'));
            disconnect();
        }
    }

    void
    on(qb::io::async::event::disconnected &&event) {
        ++g_state->disconnected;
        g_state->told_reason  = event.reason;
        g_state->told_error   = event.error_code.value();
        g_state->recorded     = this->transport().tls_failure().value();
        g_state->told_code    = event.error_code;
        g_state->told_message = event.message;
        if (g_state->clear_in_hook) // what a reconnecting client does with a dead connection's bytes
            this->out().reset();
        if (g_state->queue_in_hook)
            this->out() << LAST;
    }

    void
    on(qb::io::async::event::eos &&) {
        ++g_state->eos;
    }

    void
    on(qb::io::async::event::extracted &&) {
        ++g_state->extracted;
        if (g_state->clear_on_extract)
            this->out().reset();
        if (g_state->queue_on_extract)
            this->out() << LAST;
    }
};

class TlsServer : public qb::io::use<TlsServer>::tcp::ssl::server<TlsSession> {
public:
    void
    on(IOSession &session) {
        session.set_linger(g_state->linger);
        if (g_state->max_message_size)
            session.set_max_message_size(g_state->max_message_size);
        g_state->handle = session.transport().native_handle();
        if (SSL *const ssl = session.transport().ssl_handle(); ssl && (g_state->ignore_unexpected_eof || g_state->suspend_certificate)) {
            if (g_state->ignore_unexpected_eof)
                SSL_set_options(ssl, SSL_OP_IGNORE_UNEXPECTED_EOF);
            if (g_state->suspend_certificate)
                SSL_set_cert_cb(ssl, [](SSL *, void *) { return -1; }, nullptr); // asks to be called again: never resumed
            g_state->hooked = true;
        }
    }
};

/// The owner a session built on `output<>` alone reports to.
struct Registry {
    std::size_t released = 0;

    void
    disconnected(int) noexcept {
        ++released;
    }
};

/// A server-side session on `output<>` alone. Its transport is a TLS STREAM, as a shipped session's is: the stream's
/// destructor closes the socket, through `ssl::socket::disconnect()`.
class TlsOutputSession : public qb::io::async::output<TlsOutputSession> {
    qb::io::transport::stcp   _stream;
    qb::allocator::pipe<char> _out;
    Registry                 &_server;

public:
    constexpr static const bool has_server = true;

    std::size_t disconnected_events = 0;
    bool        clear_in_hook       = false; ///< on(event::disconnected&&) empties the output queue.
    bool        queue_in_hook       = false; ///< ...or queues output nobody will write.
    bool        close_in_hook       = false; ///< ...or closes the transport itself.

    explicit TlsOutputSession(Registry &owner)
        : _server(owner) {}

    Registry &
    server() noexcept {
        return _server;
    }
    [[nodiscard]] int
    id() const noexcept {
        return 1;
    }
    qb::io::tcp::ssl::socket &
    transport() noexcept {
        return _stream.transport();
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
        const int ret = transport().write(_out.begin(), _out.size());
        if (ret > 0)
            _out.free_front(static_cast<std::size_t>(ret));
        return ret;
    }

    void
    on(qb::io::async::event::disconnected &&) noexcept {
        ++disconnected_events;
        if (clear_in_hook)
            _out.reset();
        if (queue_in_hook)
            _out << LAST;
        if (close_in_hook)
            static_cast<void>(transport().disconnect());
    }
};

/// A standalone object on `output<>` alone over a TLS socket: it writes what it is given.
class TlsOutput : public qb::io::async::output<TlsOutput> {
    qb::io::tcp::ssl::socket  _transport;
    qb::allocator::pipe<char> _out;

public:
    std::size_t disconnected_events = 0;
    bool        clear_in_hook       = false; ///< on(event::disconnected&&) empties the output queue.
    bool        queue_in_hook       = false; ///< ...or queues output nobody will write.
    bool        close_in_hook       = false; ///< ...or closes the transport itself.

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
        return static_cast<std::size_t>(-1); // no cap: publish() admits everything
    }

    int
    write() noexcept {
        if (_out.empty()) // as `ostream::write()`: a TLS socket is never handed an empty write, which it refuses
            return 0;
        const int ret = _transport.write(_out.begin(), _out.size());
        if (ret > 0)
            _out.free_front(static_cast<std::size_t>(ret));
        return ret;
    }

    void
    on(qb::io::async::event::disconnected &&) noexcept {
        ++disconnected_events;
        if (clear_in_hook)
            _out.reset();
        if (queue_in_hook)
            _out << LAST;
        if (close_in_hook)
            static_cast<void>(transport().disconnect());
    }
};

/// A standalone object on `input<>` alone over a TLS socket: it reads and keeps.
class TlsInput : public qb::io::async::input<TlsInput> {
    qb::io::tcp::ssl::socket  _transport;
    qb::allocator::pipe<char> _in;

public:
    std::size_t disconnected_events = 0;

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
    on(qb::io::async::event::disconnected &&) noexcept {
        ++disconnected_events;
    }
};

/// A server-side session on `input<>` alone. Its transport is a TLS STREAM, as a shipped session's is: the stream's
/// destructor closes the socket, through `ssl::socket::disconnect()`.
class TlsInputSession : public qb::io::async::input<TlsInputSession> {
    qb::io::transport::stcp   _stream;
    qb::allocator::pipe<char> _in;
    Registry                 &_server;

public:
    constexpr static const bool has_server = true;

    std::size_t disconnected_events = 0;

    explicit TlsInputSession(Registry &owner)
        : _server(owner) {}

    Registry &
    server() noexcept {
        return _server;
    }
    [[nodiscard]] int
    id() const noexcept {
        return 1;
    }
    qb::io::tcp::ssl::socket &
    transport() noexcept {
        return _stream.transport();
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
        const int             ret   = transport().read(into, chunk);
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
    on(qb::io::async::event::disconnected &&) noexcept {
        ++disconnected_events;
    }
};

/// A protocol that never finds a message.
template <typename IO>
class NoMessageOf : public qb::io::async::AProtocol<IO> {
public:
    explicit NoMessageOf(IO &io) noexcept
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
using NoMessage = NoMessageOf<TlsInput>;

/// The peer resets the connection: a close with a linger of zero seconds and no shutdown first is an RST alone, not
/// a FIN (which a shutdown would send before it, and the reader would read as an EOF).
void
reset_connection(qb::io::tcp::socket &peer) {
    struct linger hard{};
    hard.l_onoff  = 1;
    hard.l_linger = 0;
    ASSERT_EQ(::setsockopt(peer.native_handle(), SOL_SOCKET, SO_LINGER, reinterpret_cast<const char *>(&hard), sizeof(hard)), 0);
    peer.close(QB_SD_NONE);
}

/// Whether `error` is what this system's send tells for a connection its peer reset: ECONNRESET (Linux) or EPIPE (macOS
/// answers the send side gone); on Windows WSAECONNRESET alone. WSAECONNABORTED (10053) is not accepted: Winsock names
/// by it a connection THIS host's stack aborted (a time-out, a protocol error) -- another cause, or the same reset told
/// otherwise by that stack; were it seen, the case fails and its run is read, never the accepted set widened to it.
bool
is_the_peers_reset(int error) {
#if defined(_WIN32)
    return error == WSAECONNRESET;
#else
    return error == ECONNRESET || error == EPIPE;
#endif
}

/// What the write callback below counts: every write a socket BIO it watches attempts, taken or refused.
std::size_t g_write_attempts = 0;

/// Counts, from here on, every write the `SSL` object's socket BIO attempts -- an alert written into a dead connection
/// is one even when the system refuses it, which neither the peer nor `BIO_number_written()` would show. The callback
/// lives as long as the BIO; the counter is global, so nothing dangles when the BIO goes with its `SSL` object.
void
count_write_attempts(SSL *ssl) {
    BIO *const bio = SSL_get_wbio(ssl);
    ASSERT_NE(bio, nullptr);
    g_write_attempts = 0;
    BIO_set_callback_ex(bio, [](BIO *, int oper, const char *, std::size_t, int, long, int ret, std::size_t *) -> long {
        if (oper == BIO_CB_WRITE)
            ++g_write_attempts;
        return ret;
    });
}

/**
 * @brief A BIO in front of a socket BIO that fails the next write, or read, once with a system error the caller
 *        names: what a socket that refuses one call does. It sets no retry flag, so OpenSSL reports the call as
 *        `SSL_ERROR_SYSCALL` -- as it does for `ENOBUFS` from a real socket, which its socket BIO does not retry.
 *        Or it answers every write "try again later", the retry flag set: what a socket BIO answers for a send
 *        buffer that takes nothing (`EWOULDBLOCK`), on every system and at every moment. It wraps the socket BIO,
 *        never chained onto it: OpenSSL before 3.5.6 leaks the socket BIO of a chain (`shared/tls_wrapping_bio.h`).
 */
namespace inject_once {
int  fail_write           = 0;     ///< The system error the next write fails with, once; 0: none.
int  fail_read            = 0;     ///< The same for the next read.
bool refuse_writes        = false; ///< Every write would block, until cleared.
bool refuse_waits         = false; ///< From `watch()` on, a call on a blocking socket would block, until cleared: counted, not made.
bool fail_write_silently  = false; ///< The next write fails, once, with no system error set.
bool fail_read_silently   = false; ///< The same for the next read.
bool fail_write_in_tls    = false; ///< The next write fails, once, with an error on OpenSSL's queue: SSL_ERROR_SSL.
bool fail_write_with_sys0 = false; ///< The next write fails, once, a system error of 0 on OpenSSL's queue: SSL_ERROR_SYSCALL.
int  fail_write_queuing   = 0;     ///< The next write fails, once, this system error on OpenSSL's queue and none set.
int  leave_after_read     = 0;     ///< Every read that brought octets leaves this system error, as an earlier call would.

/// What a session asked of the socket under it.
struct attempts {
    std::size_t writes     = 0;
    std::size_t reads      = 0;
    std::size_t could_wait = 0; ///< How many of them on a socket in blocking mode.

    bool operator==(attempts const &) const = default;
};
void
PrintTo(attempts const &what, std::ostream *out) {
    *out << what.writes << " write(s), " << what.reads << " read(s), " << what.could_wait << " on a blocking socket";
}
attempts seen;            ///< Counted from `watch()` on.
bool     watched = false; ///< Whether it counts.

/// @return Whether the call is not to be made: it could wait, and the case refuses it.
bool
count(std::size_t attempts::*call) {
    if (!watched)
        return false;
    ++(seen.*call);
    const bool could_wait = qb::io::test::followed_mode::could_wait();
    seen.could_wait += could_wait;
    return could_wait && refuse_waits;
}

int
write(BIO *self, BIO *inner, const char *in, int size) {
    if (count(&attempts::writes) || refuse_writes) {
        BIO_set_retry_write(self);
        return -1;
    }
    if (const int error = std::exchange(fail_write, 0)) {
        qb::io::socket::set_last_errno(error);
        return -1;
    }
    if (std::exchange(fail_write_silently, false)) {
        qb::io::socket::set_last_errno(0);
        return -1;
    }
    if (std::exchange(fail_write_with_sys0, false)) {
        // What OpenSSL 3.2's record layer queues for a write that failed with no system error set (OpenSSL 4.1,
        // measured); 3.0 queues nothing there -- raised here, every version reaches the arm that reads it.
        ERR_raise(ERR_LIB_SYS, 0);
        qb::io::socket::set_last_errno(0);
        return -1;
    }
    if (const int queued = std::exchange(fail_write_queuing, 0)) {
        // A system error OpenSSL saw and queued while the thread's own was cleared after it: Windows' last error, which a
        // successful Win32 call may clear.
        ERR_raise(ERR_LIB_SYS, queued);
        qb::io::socket::set_last_errno(0);
        return -1;
    }
    if (std::exchange(fail_write_in_tls, false)) {
        ERR_raise(ERR_LIB_SSL, SSL_R_BAD_LENGTH); // a reason OpenSSL 3.0 to 4.x all define (3.0 has no RECORD_LAYER_FAILURE)
        return -1;
    }
    return qb::io::test::tls_wrapping_bio::forward_write(self, inner, in, size);
}
int
read(BIO *self, BIO *inner, char *out, int size) {
    if (count(&attempts::reads)) {
        BIO_set_retry_read(self);
        return -1;
    }
    if (const int error = std::exchange(fail_read, 0)) {
        qb::io::socket::set_last_errno(error);
        return -1;
    }
    if (std::exchange(fail_read_silently, false)) {
        qb::io::socket::set_last_errno(0);
        return -1;
    }
    const int ret = qb::io::test::tls_wrapping_bio::forward_read(self, inner, out, size);
    if (ret > 0 && leave_after_read != 0)
        qb::io::socket::set_last_errno(leave_after_read);
    return ret;
}

/// The BIO in front of the socket BIO `ssl` writes through (`writes`) or reads through: the descriptor it reports is
/// still the socket's (every control is passed on).
void
install(SSL *ssl, bool writes) {
    qb::io::test::tls_wrapping_bio::wrapper<&inject_once::write, &inject_once::read>::install(ssl, writes);
}

/// Counts in `seen`, from here on, what the session of `socket` asks of it, both ways, to the end of the case.
void
watch(qb::io::tcp::ssl::socket const &socket) {
    ASSERT_NO_FATAL_FAILURE(install(socket.ssl_handle(), true));
    ASSERT_NO_FATAL_FAILURE(install(socket.ssl_handle(), false));
    qb::io::test::followed_mode::follow(socket);
    seen    = {};
    watched = true;
}
} // namespace inject_once

#if !defined(_WIN32)
/// While it lives, SIGPIPE is counted rather than ignored: a write into a connection its peer reset raises it, and an
/// application that put the default disposition back would end there.
class SigpipeCount {
    struct sigaction                  _previous{};
    static volatile std::sig_atomic_t raised;

    static void
    count(int) noexcept {
        raised = raised + 1;
    }

public:
    SigpipeCount() {
        raised = 0;
        struct sigaction counting{};
        counting.sa_handler = &SigpipeCount::count;
        sigemptyset(&counting.sa_mask);
        ::sigaction(SIGPIPE, &counting, &_previous);
    }
    SigpipeCount(SigpipeCount const &)            = delete;
    SigpipeCount &operator=(SigpipeCount const &) = delete;
    ~SigpipeCount() {
        ::sigaction(SIGPIPE, &_previous, nullptr);
    }

    [[nodiscard]] int
    count() const noexcept {
        return static_cast<int>(raised);
    }
};
volatile std::sig_atomic_t SigpipeCount::raised = 0;
#else
/// Windows raises no SIGPIPE: nothing to count.
struct SigpipeCount {
    [[nodiscard]] static int
    count() noexcept {
        return 0;
    }
};
#endif

/**
 * @brief Whether OpenSSL ends an established TLS session on a socket error (`SSL_ERROR_SYSCALL`) met by a receive or by
 *        a write of application data, the ones qb-io makes the call again after included.
 * @details OpenSSL 4 does: from the failing call on it is in its error state (`in_error_state()`, `SSL_in_init()` 1)
 *          and every call fails with `SSL_ERROR_SSL` and no system call -- measured, 4.1.0 on macOS: a reset met by a
 *          read or a write, an `ENOBUFS` or `EINTR` write, an `EINTR` read, a read waiting in a TLS 1.2 renegotiation.
 *          Not one met by the write of a handshake message -- a KeyUpdate answer a write sends first, a renegotiation's
 *          ClientHello a read sends --: that session goes on with OpenSSL 4 too. OpenSSL 3 keeps the session on all of
 *          them, and a call made again goes on (3.5.7 on Linux, 3.5.9 on macOS, 3.6.3 on Windows). Both document the
 *          error as fatal (`SSL_get_error(3)`: "no further I/O operations should be performed on the connection"). Read
 *          at run time: the library the binary runs with decides, not the headers it was built with. The cases that read
 *          it hold the measured behaviour of each major: a library that differs fails them on purpose.
 */
const bool kSocketErrorEndsTheSession = OPENSSL_version_major() >= 4;

/// What `ssl::socket::read()` and `write()` report for a socket error OpenSSL ended the session on (OpenSSL 4): a
/// connection aborted on this side -- never an error the io layer makes the call again after.
#if defined(_WIN32)
constexpr int kSessionAborted = WSAECONNABORTED;
#else
constexpr int kSessionAborted = ECONNABORTED;
#endif

/// Whether OpenSSL ended `ssl`'s session: its error state, which `SSL_state_string()` names "SSLERR" -- what
/// `ssl::socket::read()` and `write()` read to report a socket error that ended the session.
bool
in_error_state(SSL *ssl) {
    const char *state = SSL_state_string(ssl);
    return state && std::string_view(state) == "SSLERR";
}

/**
 * @brief Whether a socket filled to the octet, its peer reading nothing, still takes nothing a moment later.
 * @details Linux and Windows keep it full. macOS does not: its receive-buffer autotuning opens room within
 *          microseconds to milliseconds of the fill, and a 24-octet alert written right after it was taken 4 times
 *          in 12 with OpenSSL 4.1.0 (and the socket took 131 101 octets more within 200 ms of a fill with 3.5.9).
 */
constexpr bool kAFilledSocketStaysFull =
#if defined(__APPLE__)
    false;
#else
    true;
#endif

void first_connection(RawPeer &peer, qb::io::tcp::ssl::socket &client, qb::io::ssl::Session &session);
void settle_started(RawPeer &peer, TlsClient &client);

class TlsCloseNotify : public CleanLoop {
protected:
    State                      state;
    qb::io::tcp::listener      listener; ///< Plain TCP: the raw server peer accepts on it.
    std::uint16_t              port = 0;
    std::unique_ptr<TlsServer> server; ///< qb's TLS server, for the session cases.
    std::uint16_t              server_port = 0;
    qb::io::tcp::ssl::listener tls_listener; ///< For a server-side TLS socket the case drives itself.

    void
    SetUp() override {
        CleanLoop::SetUp();
        g_state                           = &state;
        inject_once::fail_write           = 0;
        inject_once::fail_read            = 0;
        inject_once::refuse_writes        = false;
        inject_once::refuse_waits         = false;
        inject_once::fail_write_silently  = false;
        inject_once::fail_read_silently   = false;
        inject_once::fail_write_in_tls    = false;
        inject_once::fail_write_with_sys0 = false;
        inject_once::fail_write_queuing   = 0;
        inject_once::leave_after_read     = 0;
        ASSERT_TRUE(qb::io::test::require_ssl_files());
        ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
        port = listener.local_endpoint().port();
        ASSERT_NE(port, 0u);
    }

    void
    TearDown() override {
        inject_once::watched = false; // the case's socket is gone
        server.reset();
        tls_listener.close();
        listener.close();
        CleanLoop::TearDown();
        g_state = nullptr;
    }

    /// `client` connected to `peer`, a raw OpenSSL server, both handshakes complete; `client` is non-blocking.
    void
    connect_to(RawPeer &peer, qb::io::tcp::ssl::socket &client) {
        client.set_insecure();
        const int ret = client.n_connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
        const int err = qb::io::socket::get_last_errno();
        ASSERT_TRUE(ret == 0 || qb::io::socket_no_error(err)) << "n_connect: " << ret << ", error " << err;
        ASSERT_EQ(listener.accept(peer.tcp), qb::io::SocketStatus::Done);
        ASSERT_NO_FATAL_FAILURE(peer.attach());
        const auto deadline = steady::now() + kWithinTheLinger;
        for (;;) {
            const int ours   = client.handshake_status();
            const int theirs = peer.handshake_step();
            ASSERT_GE(ours, 0) << "the client's handshake failed: " << client.get_last_ssl_error_string();
            ASSERT_GE(theirs, 0) << "the raw server's handshake failed";
            if (ours == 1 && theirs == 1)
                break;
            ASSERT_LT(steady::now(), deadline) << "the handshake did not complete";
            std::this_thread::sleep_for(1ms);
        }
    }

    /// qb's TLS server listens.
    void
    start_server() {
        server = std::make_unique<TlsServer>();
        server->transport().init(
            qb::io::ssl::Context::server(qb::io::test::ssl_resource_path("cert.pem"), qb::io::test::ssl_resource_path("key.pem")));
        ASSERT_EQ(server->transport().listen_v4(0, "127.0.0.1"), 0);
        server_port = server->transport().local_endpoint().port();
        server->start();
    }

    /// `peer`, a raw OpenSSL client, connects to qb's TLS server and completes its handshake with the session.
    void
    connect_to_server(RawPeer &peer) {
        ASSERT_NO_FATAL_FAILURE(start_server());
        ASSERT_EQ(peer.tcp.connect_v4("127.0.0.1", server_port), qb::io::SocketStatus::Done);
        ASSERT_NO_FATAL_FAILURE(peer.attach());
        const auto deadline = steady::now() + kWithinTheLinger;
        for (;;) {
            qb::io::async::run(EVRUN_NOWAIT);
            const int theirs = peer.handshake_step();
            ASSERT_GE(theirs, 0) << "the raw client's handshake failed";
            if (theirs == 1)
                break;
            ASSERT_LT(steady::now(), deadline) << "the handshake did not complete";
            std::this_thread::sleep_for(1ms);
        }
    }

    /// Whether the session under test lingers through close_after_deliver().
    bool
    session_lingering() {
        for (auto &[id, session] : server->sessions())
            if (session->lingering())
                return true;
        return false;
    }

    /// What the first pass of the loop that dispatches something dispatches, a millisecond between passes, 1000 at most.
    /// Bounded in passes: the backend reports what was asked for at a pass of its choosing -- the first one under epoll,
    /// the second on Windows once a pass waits for this socket's readability --, and a host that stops this thread leaves
    /// one pass, or none, to any span of time.
    static std::size_t
    first_events() {
        std::size_t events = 0;
        for (int pass = 0; pass < 1000 && events == 0; ++pass) {
            if (pass)
                std::this_thread::sleep_for(1ms);
            events = events_in(1);
        }
        return events;
    }

    /// The end a lingering session told, whole: compared with the control's -- a bound that elapsed with no ask.
    struct Told {
        int  destroyed, disconnected, reason, error, eos;
        bool operator==(Told const &) const = default;
    };
    [[nodiscard]] Told
    told_end() const {
        return {state.destroyed, state.disconnected, state.told_reason, state.told_error, state.eos};
    }

    /// `peer`, a raw OpenSSL client, asks qb's TLS server for the lingering close; the session delivers, sends its
    /// close_notify and lingers with a bound of `bound`; `ask` is made of it. With `away`, the test's thread then stays
    /// away from the loop past the bound: the bound's event and the writability asked for come as ONE dispatch.
    /// With `run_to_end`, the loop then runs until the session ends.
    template <typename Ask>
    void
    lingering_session_asked(RawPeer &peer, Ask &&ask, bool away, std::chrono::milliseconds bound = 100ms, bool run_to_end = true) {
        state        = State{};
        state.linger = bound;
        ASSERT_NO_FATAL_FAILURE(connect_to_server(peer));
        ASSERT_TRUE(peer.write("cad\n"));
        // The pass that delivers begins the linger. The reply is read with the loop left alone from there on: another pass, a
        // stop of the host past the bound before it, would end the session before it is asked.
        ASSERT_TRUE(pump_while_not([&] { return state.eos == 1; }, kWithinTheLinger)) << "the session never delivered";
        std::string received;
        for (const auto give_up = steady::now() + kWithinTheLinger; received.size() < LAST.size() && steady::now() < give_up;) {
            char buffer[256];
            ERR_clear_error();
            const int n = SSL_read(peer.ssl, buffer, static_cast<int>(sizeof(buffer)));
            if (n > 0)
                received.append(buffer, static_cast<std::size_t>(n));
            else
                std::this_thread::sleep_for(1ms);
        }
        ASSERT_EQ(received, LAST);
        ASSERT_TRUE(session_lingering()) << "the case proves nothing: the session did not linger";
        ASSERT_EQ(state.eos, 1) << "the delivery's own eos was not told: the case proves nothing";
        for (auto &[id, session] : server->sessions())
            ask(*session);
        if (away)
            std::this_thread::sleep_for(bound + 150ms); // past the bound, the loop not run
        if (run_to_end)
            static_cast<void>(pump_while_not([&] { return state.destroyed == 1; }, kWithinTheLinger));
    }

    /// Runs the loop until the server's one session has completed ITS handshake: it has read the client's Finished and,
    /// over TLS 1.3, written its session tickets -- from here on it writes nothing by itself, and its socket takes
    /// application data. `connect_to_server()` returns when the CLIENT's handshake is complete, its Finished written:
    /// the session reads it in a dispatch that comes later, and a pump of 20 ms was a guess at when.
    void
    settle_session() {
        ASSERT_TRUE(pump_while_not([&] {
            if (!server || server->sessions().empty())
                return false;
            SSL *const ssl = server->sessions().begin()->second->transport().ssl_handle();
            return ssl != nullptr && SSL_is_init_finished(ssl) != 0;
        })) << "the session never completed its handshake";
    }

    /// `accepted`, a qb TLS socket on the server's side of a connection `peer`, a raw OpenSSL client, opened: both
    /// handshakes complete, `accepted` non-blocking.
    void
    accept_from(RawPeer &peer, qb::io::tcp::ssl::socket &accepted) {
        tls_listener.init(qb::io::ssl::create_server_context(TLS_server_method(), qb::io::test::ssl_resource_path("cert.pem"),
                                                             qb::io::test::ssl_resource_path("key.pem")));
        ASSERT_EQ(tls_listener.listen_v4(0, "127.0.0.1"), 0);
        ASSERT_EQ(peer.tcp.connect_v4("127.0.0.1", tls_listener.local_endpoint().port()), qb::io::SocketStatus::Done);
        ASSERT_EQ(tls_listener.accept(accepted), 0);
        ASSERT_EQ(accepted.set_nonblocking(true), 0);
        ASSERT_NO_FATAL_FAILURE(peer.attach());
        const auto deadline = steady::now() + kWithinTheLinger;
        for (;;) {
            const int ours   = accepted.handshake_status();
            const int theirs = peer.handshake_step();
            ASSERT_GE(ours, 0) << "the accepted socket's handshake failed: " << accepted.get_last_ssl_error_string();
            ASSERT_GE(theirs, 0) << "the raw client's handshake failed";
            if (ours == 1 && theirs == 1)
                break;
            ASSERT_LT(steady::now(), deadline) << "the handshake did not complete";
            std::this_thread::sleep_for(1ms);
        }
    }

    /// A session saved from a first connection on a bare TLS socket that `end` ends -- and then lets go of -- resumes.
    template <typename End>
    void
    expect_resumption_after(End &&end) {
        RawContext           context{RawContext::role::server};
        qb::io::ssl::Session session{};
        {
            RawPeer                  peer{context, RawContext::role::server};
            qb::io::tcp::ssl::socket client;
            ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
            ASSERT_NO_FATAL_FAILURE(first_connection(peer, client, session));
            end(client);
        }
        RawPeer                  peer{context, RawContext::role::server};
        qb::io::tcp::ssl::socket client;
        client.resume(session);
        qb::io::ssl::free_session(session);
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
        EXPECT_EQ(SSL_session_reused(client.ssl_handle()), 1) << "the client made a full handshake: its saved session was discarded";
        static_cast<void>(client.disconnect());
        client.close();
    }

    /// A standalone client whose raw peer ends the TLS session FIRST -- its close_notify, its sending side shut down --
    /// and then reads to the end: what that peer read.
    TlsEnd
    peer_ends_a_client(int max_version) {
        TlsEnd end;
        [&] {
            RawContext context{RawContext::role::server, max_version};
            RawPeer    peer{context, RawContext::role::server};
            TlsClient  client;
            ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
            client.start();
            ASSERT_NO_FATAL_FAILURE(settle_started(peer, client)); // what the handshake left for it read (TLS 1.3)
            ASSERT_EQ(peer.close_notify(), 0) << "the peer's own close_notify was not sent";
            ASSERT_EQ(::shutdown(peer.tcp.native_handle(), QB_SD_SEND), 0);
            ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
            EXPECT_EQ(client.reason, 0) << "the peer's close_notify must read as the peer's end of the connection";
            EXPECT_EQ(client.system_error, 0);
            EXPECT_EQ(closing(), 0u) << "a connection its peer ended is closed outright";
            end = peer.read_to_end();
        }();
        return end;
    }

    /// The same for a server session: the raw client ends the TLS session first and waits for the session's answer.
    TlsEnd
    peer_ends_a_session(int max_version) {
        TlsEnd end;
        [&] {
            RawContext context{RawContext::role::client, max_version};
            RawPeer    peer{context, RawContext::role::client};
            ASSERT_NO_FATAL_FAILURE(connect_to_server(peer));
            ASSERT_NO_FATAL_FAILURE(settle_session()); // the session's handshake complete: its tickets written (TLS 1.3)
            ASSERT_EQ(state.destroyed, 0);
            ASSERT_EQ(peer.close_notify(), 0) << "the peer's own close_notify was not sent";
            ASSERT_EQ(::shutdown(peer.tcp.native_handle(), QB_SD_SEND), 0);
            ASSERT_TRUE(pump_while_not([&] { return state.destroyed == 1; })) << "the session did not end on its peer's close_notify";
            end = peer.read_to_end();
        }();
        return end;
    }

    /// The whole of a standalone client's own close, as its raw peer read it: `how` ends the connection -- with
    /// nothing of the peer's left unread on the client's side (`settle_started()`), which is what makes an "at once"
    /// among them end on a FIN.
    template <typename How>
    TlsEnd
    client_ends(How &&how, int max_version = 0) {
        RawContext context{RawContext::role::server, max_version};
        RawPeer    peer{context, RawContext::role::server};
        TlsClient  client;
        TlsEnd     end;
        [&] {
            ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
            client.start();
            ASSERT_NO_FATAL_FAILURE(settle_started(peer, client));
            client.publish(LAST);
            ASSERT_TRUE(pump_while_not([&] { return client.queued() == 0u; })) << "the client's last bytes were never written";
            how(client);
            ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; })) << "the client was never disposed";
            EXPECT_FALSE(client.transport().is_open());
            end = peer.read_to_end();
        }();
        return end;
    }

    /// The whole of a server session's own close, as its raw peer read it: `command` is what the peer asks for.
    TlsEnd
    session_ends(std::string_view command, RawPeer &peer) {
        TlsEnd end;
        [&] {
            ASSERT_NO_FATAL_FAILURE(connect_to_server(peer));
            ASSERT_TRUE(peer.write(std::string(command) + "\n"));
            end = peer.read_to_end();
        }();
        return end;
    }
};

/**
 * @brief One octet from the server, read by the client: nothing is left unread on the client's side.
 * @details A TLS 1.3 server sends its session tickets after the handshake, and a socket driven by hand has not read
 *          them. A direct `disconnect()` is a TCP shutdown in both directions: with input unread it is a reset on
 *          Windows, which destroys what the peer has not read yet -- the alert with the rest. The io objects read
 *          them in the first dispatch that finds them readable, and their own close goes through the loop: a case
 *          whose object closes "at once" settles it too (`settle_started()`).
 */
void
settle(RawPeer &peer, qb::io::tcp::ssl::socket &client) {
    ASSERT_TRUE(peer.write("x"));
    char       octet    = 0;
    const auto deadline = steady::now() + kWithinTheLinger;
    int        got      = 0;
    while ((got = client.read(&octet, 1)) == 0 && steady::now() < deadline)
        std::this_thread::sleep_for(1ms);
    ASSERT_EQ(got, 1) << "the client never read the server's octet";
}

/**
 * @brief `settle()` for an io object that is started: one line from the server, read by the client as a message.
 * @details What a TLS 1.3 server sends after the handshake -- its session tickets -- lies before that line in the
 *          stream, so once the line is a message nothing the server sent is unread in the client's socket. An io
 *          object reads the tickets in the first dispatch that finds them READABLE, which is its first dispatch only
 *          where they have reached its socket by then. A case that then closed "at once" -- a linger of zero: a plain
 *          close of the descriptor; the object's destruction: a shutdown, then the close -- closed a socket with the
 *          peer's octets unread, or about to arrive: a reset where the case asserts the FIN (the macOS CI: "no FIN
 *          followed the close_notify: SSL_ERROR_ZERO_RETURN (6); 17 octets before, 0 after, socket error 54"; Huly
 *          QB-1283). `set_linger()` documents that reset; what was wrong was the premise that nothing was
 *          unread.
 */
void
settle_started(RawPeer &peer, TlsClient &client) {
    const std::size_t before = client.messages;
    ASSERT_TRUE(peer.write("settled\n")) << "the server could not send its line";
    ASSERT_TRUE(pump_while_not([&] { return client.messages == before + 1; }))
        << "the case proves nothing: the client never read its server's line -- what the handshake left for it is unread";
}

/// The first connection of a resumption case: settled, and the session saved while the connection is up.
void
first_connection(RawPeer &peer, qb::io::tcp::ssl::socket &client, qb::io::ssl::Session &session) {
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    session = client.get_session();
    ASSERT_TRUE(session.is_valid());
}

/// One alert, then the FIN, and nothing else: how a stream this side ended reads to an OpenSSL peer.
#define EXPECT_CLEAN_END(end, last_bytes)                                                             \
    do {                                                                                              \
        EXPECT_EQ((end).received, (last_bytes)) << "the peer did not read this side's last bytes";    \
        EXPECT_TRUE((end).clean()) << "the peer read no close_notify: " << (end).text();              \
        EXPECT_EQ((end).octets_after, 0u) << "something followed the close_notify: " << (end).text(); \
        EXPECT_TRUE((end).fin) << "no FIN followed the close_notify: " << (end).text();               \
    } while (false)

} // namespace tls_close_notify_test

using namespace tls_close_notify_test;

// ─────────────────────────────── a standalone object ends its connection ───────────────────────────────

TEST_F(TlsCloseNotify, AClientThatDisconnectsSendsCloseNotifyBeforeTheFin) {
    const TlsEnd end = client_ends([](TlsClient &client) { client.disconnect(); });
    note("client disconnect()", end);
    EXPECT_CLEAN_END(end, LAST);
}

TEST_F(TlsCloseNotify, AClientThatDisconnectsSendsCloseNotifyOverTls12) {
    const TlsEnd end = client_ends([](TlsClient &client) { client.disconnect(); }, TLS1_2_VERSION);
    note("client disconnect(), TLS 1.2", end);
    EXPECT_CLEAN_END(end, LAST);
}

TEST_F(TlsCloseNotify, AClientThatDisconnectsNowSendsCloseNotifyBeforeTheFin) {
    const TlsEnd end = client_ends([](TlsClient &client) { client.drop_now(); });
    note("client disconnect_now()", end);
    EXPECT_CLEAN_END(end, LAST);
}

// close_after_deliver() on a standalone object: the delivery first, then the alert, then the descriptor goes to the loop.
TEST_F(TlsCloseNotify, AClientThatClosesAfterDeliverSendsCloseNotifyBeforeTheFin) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsClient  client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    client.publish(LAST);
    client.close_after_deliver(); // asked for while the last bytes are still queued: they are delivered first
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; })) << "the client was never disposed";
    const TlsEnd end = peer.read_to_end();
    note("client close_after_deliver()", end);
    EXPECT_CLEAN_END(end, LAST);
}

// A linger of zero is "do not wait for the peer", not "cut the stream": what was written is ended properly, then the
// descriptor is closed in the call.
TEST_F(TlsCloseNotify, AClientThatClosesAtOnceStillSendsCloseNotify) {
    const TlsEnd end = client_ends([](TlsClient &client) {
        client.set_linger(qb::duration::zero());
        client.disconnect();
    });
    note("client disconnect(), linger zero", end);
    EXPECT_EQ(closing(), 0u) << "a linger of zero left the descriptor to the loop";
    EXPECT_CLEAN_END(end, LAST);
}

// "At once" with the peer's bytes UNREAD is a reset -- `set_linger(zero)` says so -- and what the peer had received
// and not read yet is its TCP stack's to keep or to destroy: Linux keeps it (the peer reads the alert, then the
// reset), Windows destroys it (the peer reads the reset alone). Either way the peer is never shown a FIN with no
// alert: the stream ends cleanly or it ends on an error.
TEST_F(TlsCloseNotify, AnAtOnceCloseWithInputUnreadIsAlertedOrReset) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsClient  client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.set_linger(qb::duration::zero());
    client.start();
    // What the handshake left for it read (TLS 1.3: the session tickets), so that the input waited for below is the
    // peer's bytes and nothing else (a pump of 20 ms stood here, a guess at when the tickets were read).
    ASSERT_NO_FATAL_FAILURE(settle_started(peer, client));
    ASSERT_TRUE(peer.write("unread\n"));
    // It is in the client's socket -- waited for, not slept for: a close before it arrived is another sequence, a FIN
    // and then the reset --, and no loop pass reads it:
    ASSERT_TRUE(wait_for_input(client.transport().native_handle())) << "the case proves nothing: the peer's bytes never arrived";
    client.disconnect(); // the dispatch this feeds disposes at once
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
    EXPECT_EQ(client.messages, 1u) << "the case proves nothing: the client read the peer's bytes";
    const TlsEnd end = peer.read_to_end();
    note("client disconnect(), linger zero, input unread", end);
    EXPECT_FALSE(end.unexpected_eof()) << "the peer read an end of stream with no alert: " << end.text();
#if defined(__linux__)
    EXPECT_TRUE(end.clean()) << "Linux keeps what the peer had received: the alert, written before the reset: " << end.text();
    EXPECT_FALSE(end.fin) << "the case proves nothing: the close with input unread was not a reset: " << end.text();
#else
    EXPECT_TRUE(end.clean() || end.error == SSL_ERROR_SYSCALL) << end.text();
#endif
}

// What a TLS 1.3 server sends after the handshake -- its session tickets -- is the peer's bytes like any other, and
// nobody asked for them: a client that closes "at once" before a read took them resets its peer all the same. The
// object's reading is suspended here, so that no dispatch reads them wherever they arrive; a reading object reads them
// in the first dispatch that finds them readable, which a close "at once" may come before (the red of the macOS CI
// that `settle_started()` answers: the same end as this one, where a FIN was asserted).
TEST_F(TlsCloseNotify, AnAtOnceCloseWithTheSessionTicketsUnreadIsAlertedOrReset) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsClient  client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    ASSERT_EQ(SSL_version(client.transport().ssl_handle()), TLS1_3_VERSION) << "the case proves nothing: no ticket follows the handshake";
    ASSERT_TRUE(wait_for_input(client.transport().native_handle())) << "the case proves nothing: the server sent no session ticket";
    client.set_linger(qb::duration::zero());
    client.pause_reading(); // before the first start(): it holds from there
    client.start();
    client.publish(LAST);
    ASSERT_TRUE(pump_while_not([&] { return client.queued() == 0u; })) << "the client's last bytes were never written";
    ASSERT_TRUE(input_waiting(client.transport().native_handle())) << "the case proves nothing: something read the tickets";
    client.disconnect();
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
    const TlsEnd end = peer.read_to_end();
    note("client disconnect(), linger zero, the session tickets unread", end);
    EXPECT_FALSE(end.unexpected_eof()) << "the peer read an end of stream with no alert: " << end.text();
#if defined(__linux__)
    EXPECT_EQ(end.received, LAST) << "Linux keeps what the peer had received: this side's last bytes: " << end.text();
    EXPECT_TRUE(end.clean()) << "Linux keeps what the peer had received: the alert, written before the reset: " << end.text();
    EXPECT_FALSE(end.fin) << "the case proves nothing: the close with the tickets unread was not a reset: " << end.text();
#else
    EXPECT_TRUE(end.clean() || end.error == SSL_ERROR_SYSCALL) << end.text();
#endif
}

// A size guard closes at once too, and the peer is the one that sent too much: it is told all the same, when what
// this side had to say was written.
TEST_F(TlsCloseNotify, AClientItsSizeGuardEndsStillSendsCloseNotify) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsClient  client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.set_max_message_size(16);
    client.start();
    ASSERT_TRUE(peer.write(std::string(512, 'x') + "\n"));
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
    EXPECT_EQ(client.reason, static_cast<int>(qb::io::async::event::disconnect_reason::message_too_large));
    EXPECT_EQ(closing(), 0u) << "a size guard left the descriptor to the loop";
    const TlsEnd end = peer.read_to_end();
    note("client message_too_large", end);
    EXPECT_CLEAN_END(end, "");
}

// The destructor of an object that is still connected closes at once, as before -- and ends the TLS stream first.
TEST_F(TlsCloseNotify, AClientDestroyedWhileConnectedSendsCloseNotify) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    auto       client = std::make_unique<TlsClient>();
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client->transport()));
    client->start();
    ASSERT_NO_FATAL_FAILURE(settle_started(peer, *client)); // nothing unread: this close is asserted to end on a FIN
    client->publish(LAST);
    ASSERT_TRUE(pump_while_not([&] { return client->queued() == 0u; }));
    client.reset();
    const TlsEnd end = peer.read_to_end();
    note("client destroyed while connected", end);
    EXPECT_CLEAN_END(end, LAST);
}

// The two one-way bases take the same path: an `output<>` object that wrote everything it was given...
TEST_F(TlsCloseNotify, AnOutputObjectThatDisconnectsSendsCloseNotifyBeforeTheFin) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsOutput  object;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, object.transport()));
    ASSERT_NO_FATAL_FAILURE(settle(peer, object.transport()));
    object.start();
    object.publish(LAST);
    ASSERT_TRUE(pump_while_not([&] { return object.pendingWrite() == 0u; }));
    object.disconnect();
    ASSERT_TRUE(pump_while_not([&] { return object.disconnected_events == 1u; }));
    const TlsEnd end = peer.read_to_end();
    note("output<> disconnect()", end);
    EXPECT_CLEAN_END(end, LAST);
}

// ...and one that drops what it still had queued: no alert.
TEST_F(TlsCloseNotify, AnOutputObjectThatDropsQueuedOutputSendsNoCloseNotify) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsOutput  object;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, object.transport()));
    ASSERT_NO_FATAL_FAILURE(settle(peer, object.transport()));
    object.start();
    pump(20ms);
    ASSERT_EQ(object.disconnected_events, 0u) << "the case proves nothing: the object ended before it queued anything";
    object.publish(std::string(CUT, 'c'));
    object.disconnect(); // the dispatch this feeds disposes before any write
    ASSERT_TRUE(pump_while_not([&] { return object.disconnected_events == 1u; }));
    EXPECT_EQ(object.pendingWrite(), CUT) << "the case proves nothing: nothing was left queued";
    const TlsEnd end = peer.read_to_end();
    note("output<> disconnect() with output queued", end);
    EXPECT_LT(end.received.size(), CUT) << "the case proves nothing: everything queued was written";
    EXPECT_FALSE(end.clean()) << "a stream cut short was ended as a whole one: " << end.text();
}

// ...whatever its hook does with the queue afterwards.
TEST_F(TlsCloseNotify, AnOutputObjectWhoseHookClearsItsQueueSendsNoCloseNotify) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsOutput  object;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, object.transport()));
    ASSERT_NO_FATAL_FAILURE(settle(peer, object.transport()));
    object.clear_in_hook = true;
    object.start();
    pump(20ms);
    ASSERT_EQ(object.disconnected_events, 0u) << "the case proves nothing: the object ended before it queued anything";
    object.publish(std::string(CUT, 'c'));
    object.disconnect();
    ASSERT_TRUE(pump_while_not([&] { return object.disconnected_events == 1u; }));
    EXPECT_EQ(object.pendingWrite(), 0u) << "the case proves nothing: the hook left the queue as it was";
    const TlsEnd end = peer.read_to_end();
    note("output<> disconnect(), its hook clears the queue", end);
    EXPECT_LT(end.received.size(), CUT) << "the case proves nothing: everything queued was written";
    EXPECT_FALSE(end.clean()) << "a stream cut short was ended as a whole one: " << end.text();
}

TEST_F(TlsCloseNotify, AnOutputObjectWhoseHookClosesItsTransportWithOutputQueuedSendsNoCloseNotify) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsOutput  object;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, object.transport()));
    ASSERT_NO_FATAL_FAILURE(settle(peer, object.transport()));
    object.close_in_hook = true;
    object.start();
    pump(20ms);
    ASSERT_EQ(object.disconnected_events, 0u) << "the case proves nothing: the object ended before it queued anything";
    object.publish(std::string(CUT, 'c'));
    object.disconnect();
    ASSERT_TRUE(pump_while_not([&] { return object.disconnected_events == 1u; }));
    EXPECT_EQ(object.pendingWrite(), CUT) << "the case proves nothing: nothing was left queued";
    const TlsEnd end = peer.read_to_end();
    note("output<> disconnect() with output queued, its hook closes the transport", end);
    EXPECT_FALSE(end.clean()) << "a stream cut short was ended as a whole one: " << end.text();
}

TEST_F(TlsCloseNotify, AnOutputObjectWhoseHookQueuesOutputSendsNoCloseNotify) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsOutput  object;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, object.transport()));
    ASSERT_NO_FATAL_FAILURE(settle(peer, object.transport()));
    object.queue_in_hook = true;
    object.start();
    pump(20ms);
    ASSERT_EQ(object.disconnected_events, 0u);
    object.disconnect();
    ASSERT_TRUE(pump_while_not([&] { return object.disconnected_events == 1u; }));
    EXPECT_EQ(object.pendingWrite(), LAST.size()) << "the case proves nothing: the hook queued nothing";
    const TlsEnd end = peer.read_to_end();
    note("output<> disconnect(), its hook queues output", end);
    EXPECT_TRUE(end.received.empty());
    EXPECT_FALSE(end.clean()) << "a stream cut short was ended as a whole one: " << end.text();
}

// An `input<>` object has no output to drop: its own end of the connection is always a whole stream's.
TEST_F(TlsCloseNotify, AnInputObjectThatDisconnectsSendsCloseNotifyBeforeTheFin) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsInput   object;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, object.transport()));
    ASSERT_NE(object.switch_protocol<NoMessage>(object), nullptr);
    object.start();
    pump(20ms);
    ASSERT_EQ(object.disconnected_events, 0u) << "the case proves nothing: the object ended before its disconnect()";
    object.disconnect();
    ASSERT_TRUE(pump_while_not([&] { return object.disconnected_events == 1u; }));
    const TlsEnd end = peer.read_to_end();
    note("input<> disconnect()", end);
    EXPECT_CLEAN_END(end, "");
}

// The socket alone, no io object: disconnect() is the call that ends a TLS connection.
TEST_F(TlsCloseNotify, ASocketThatDisconnectsSendsCloseNotifyBeforeTheFin) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    ASSERT_EQ(client.write(LAST.data(), LAST.size()), static_cast<int>(LAST.size()));
    static_cast<void>(client.disconnect());
    const TlsEnd end = peer.read_to_end();
    note("ssl::socket::disconnect()", end);
    EXPECT_CLEAN_END(end, LAST);
    client.close();
}

// A connection upgraded to TLS after a plain-text exchange (`init_client()`: STARTTLS) ends as any other.
TEST_F(TlsCloseNotify, ASocketUpgradedToTlsSendsCloseNotifyToo) {
    RawContext          context{RawContext::role::server};
    RawPeer             peer{context, RawContext::role::server};
    qb::io::tcp::socket plain;
    ASSERT_EQ(plain.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
    ASSERT_EQ(listener.accept(peer.tcp), qb::io::SocketStatus::Done);
    qb::io::tcp::ssl::socket client(nullptr, plain);
    client.set_insecure();
    ASSERT_EQ(client.init_client("localhost"), 0);
    ASSERT_EQ(client.set_nonblocking(true), 0);
    ASSERT_NO_FATAL_FAILURE(peer.attach());
    const auto deadline = steady::now() + kWithinTheLinger;
    for (;;) {
        const int ours   = client.handshake_status();
        const int theirs = peer.handshake_step();
        ASSERT_GE(ours, 0);
        ASSERT_GE(theirs, 0);
        if (ours == 1 && theirs == 1)
            break;
        ASSERT_LT(steady::now(), deadline) << "the handshake did not complete";
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    static_cast<void>(client.disconnect());
    const TlsEnd end = peer.read_to_end();
    note("init_client() upgrade, disconnect()", end);
    EXPECT_CLEAN_END(end, "");
    client.close();
}

// ─────────────────────────────── a server session ends its connection ───────────────────────────────

// disconnect() with everything written: the server releases the session at once and the loop closes the descriptor
// after the peer -- the alert leaves before the descriptor does.
TEST_F(TlsCloseNotify, ASessionThatDisconnectsSendsCloseNotifyBeforeTheFin) {
    RawContext   context{RawContext::role::client};
    RawPeer      peer{context, RawContext::role::client};
    const TlsEnd end = session_ends("bye", peer);
    note("session disconnect()", end);
    EXPECT_CLEAN_END(end, LAST);
    EXPECT_EQ(state.destroyed, 1);
}

// close_after_deliver(): the alert goes after the delivered bytes and before the half-close, and the session then
// waits for its peer. A peer that answers with its own close_notify has ended the stream: the session is released
// at once, not at linger().
TEST_F(TlsCloseNotify, ASessionThatClosesAfterDeliverSendsCloseNotifyAndEndsOnThePeersOwn) {
    RawContext   context{RawContext::role::client};
    RawPeer      peer{context, RawContext::role::client};
    const TlsEnd end = session_ends("cad", peer);
    note("session close_after_deliver()", end);
    EXPECT_CLEAN_END(end, LAST);
    EXPECT_EQ(state.destroyed, 0) << "the session did not wait for its peer";
    const auto answered = steady::now();
    static_cast<void>(peer.close_notify()); // and the TCP connection stays open
    EXPECT_TRUE(pump_while_not([&] { return state.destroyed == 1; }, kWithinTheLinger))
        << "the peer's close_notify did not end the session's linger (" << ms_since(answered) << " ms of a 20 s bound)";
}

TEST_F(TlsCloseNotify, ASessionThatClosesAtOnceStillSendsCloseNotify) {
    RawContext   context{RawContext::role::client};
    RawPeer      peer{context, RawContext::role::client};
    const TlsEnd end = session_ends("now", peer);
    note("session disconnect(), linger zero", end);
    EXPECT_CLEAN_END(end, LAST);
    EXPECT_EQ(closing(), 0u) << "a linger of zero left the descriptor to the loop";
}

// A session its size guard ends closes with the session, at once; what it had to say was written: it says so.
TEST_F(TlsCloseNotify, ASessionItsSizeGuardEndsStillSendsCloseNotify) {
    state.max_message_size = 16;
    RawContext   context{RawContext::role::client};
    RawPeer      peer{context, RawContext::role::client};
    const TlsEnd end = session_ends(std::string(512, 'x'), peer);
    note("session message_too_large", end);
    EXPECT_CLEAN_END(end, "");
    EXPECT_EQ(state.destroyed, 1);
    EXPECT_EQ(closing(), 0u) << "a size guard left the descriptor to the loop";
}

TEST_F(TlsCloseNotify, ASessionThatClosesAfterDeliverSendsCloseNotifyOverTls12) {
    RawContext   context{RawContext::role::client, TLS1_2_VERSION};
    RawPeer      peer{context, RawContext::role::client};
    const TlsEnd end = session_ends("cad", peer);
    note("session close_after_deliver(), TLS 1.2", end);
    EXPECT_CLEAN_END(end, LAST);
}

// The session's linger reads its peer through TLS after its own alert. A TLS 1.3 peer may still update its keys and
// ask the session to update its own: the request is processed, never answered -- the session writes nothing after its
// close_notify -- and the linger goes on to the peer's end.
TEST_F(TlsCloseNotify, APeersKeyUpdateDuringTheLingerDoesNotEndIt) {
    RawContext   context{RawContext::role::client};
    RawPeer      peer{context, RawContext::role::client};
    const TlsEnd end = session_ends("cad", peer);
    EXPECT_CLEAN_END(end, LAST);
    ASSERT_EQ(state.destroyed, 0);
    ASSERT_EQ(SSL_version(peer.ssl), TLS1_3_VERSION);
    ASSERT_EQ(SSL_key_update(peer.ssl, SSL_KEY_UPDATE_REQUESTED), 1);
    ASSERT_TRUE(peer.write("after the key update\n")); // the KeyUpdate leaves with it, then data under the new key
    pump(100ms);
    EXPECT_EQ(state.destroyed, 0) << "a key update, or what followed it, ended the session's linger";
    static_cast<void>(peer.close_notify());
    EXPECT_TRUE(pump_while_not([&] { return state.destroyed == 1; }, kWithinTheLinger)) << "the peer's close_notify did not end the linger";
}

// A lingering session has ended its stream: output published to it afterwards -- a broadcast that reaches it, a late
// reply -- cannot be sent. Its write fails and the session is released at once, as before the alert existed. OpenSSL
// refuses that write with no system call, so the thread's last socket error is what an earlier read left -- a
// would-block, after any read that found an incomplete record: the io layer must not read it as "try again", for
// ever, on a socket that stays writable. What the read leaves is the system's (a would-block on Linux; Windows may
// have reset it by the time of the write): the case that decides on every system is the next one, at the socket.
TEST_F(TlsCloseNotify, ASessionPublishedToWhileItLingersIsReleasedAtOnce) {
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    ASSERT_NO_FATAL_FAILURE(connect_to_server(peer));
    ASSERT_TRUE(peer.write("cad\n"));
    const TlsEnd end = peer.read_to_end(kWithinTheLinger, LAST.size());
    ASSERT_EQ(end.received, LAST);
    pump(50ms);
    ASSERT_EQ(state.destroyed, 0) << "the case proves nothing: the session did not linger";
    const char head[3] = {0x17, 0x03, 0x03}; // the first octets of a record: the session's read finds no whole one
    ASSERT_EQ(qb::io::socket::send(peer.tcp.native_handle(), head, 3), 3);
    pump(20ms);
    ASSERT_EQ(state.destroyed, 0) << "the case proves nothing: an incomplete record ended the linger";
    server->stream("late\n"); // a broadcast: every session of the server is published to
    EXPECT_TRUE(pump_while_not([&] { return state.destroyed == 1; }, kWithinTheLinger))
        << "the session was not released: its write was armed again and again, or it lingered on";
}

// What a lingering session published to is TOLD at its end: the refusal of its write -- a write after the end of the
// stream, EPIPE (WSAESHUTDOWN on Windows) --, never an earlier call's error and never a clean end.
// OpenSSL refuses that write with no system call: the session was told whatever the thread's last socket error
// was -- "Operation timed out" in the suite's own shape --, or a clean end when it was 0. `planted` is what an earlier,
// unrelated call of this thread left (-1: nothing planted); `incomplete_record` the suite's own shape.
void
published_to_while_it_lingers_is_told_its_writes_refusal(State &state, TlsServer &server, RawPeer &peer, int planted, bool incomplete_record) {
    ASSERT_TRUE(peer.write("cad\n"));
    const TlsEnd end = peer.read_to_end(kWithinTheLinger, LAST.size());
    ASSERT_EQ(end.received, LAST);
    pump(50ms);
    ASSERT_EQ(state.destroyed, 0) << "the case proves nothing: the session did not linger";
    if (incomplete_record) {
        const char head[3] = {0x17, 0x03, 0x03}; // the first octets of a record: the session's read finds no whole one
        ASSERT_EQ(qb::io::socket::send(peer.tcp.native_handle(), head, 3), 3);
        pump(20ms);
        ASSERT_EQ(state.destroyed, 0) << "the case proves nothing: an incomplete record ended the linger";
    }
    server.stream("late\n"); // a broadcast: the lingering session is published to
    if (planted >= 0)
        qb::io::socket::set_last_errno(planted); // what an earlier, unrelated call of this thread left
    EXPECT_TRUE(pump_while_not([&] { return state.destroyed == 1; }, kWithinTheLinger)) << "the session was never released";
    EXPECT_EQ(state.disconnected, 1);
    EXPECT_EQ(state.told_reason, 0);
#ifdef _WIN32
    EXPECT_EQ(state.told_error, WSAESHUTDOWN) << "its write's refusal was not what it was told";
#else
    EXPECT_EQ(state.told_error, EPIPE) << "its write's refusal was not what it was told";
#endif
}

TEST_F(TlsCloseNotify, ALingeringSessionPublishedToAfterAnIncompleteRecordIsToldItsWritesRefusal) {
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    ASSERT_NO_FATAL_FAILURE(connect_to_server(peer));
    published_to_while_it_lingers_is_told_its_writes_refusal(state, *server, peer, -1, true);
}

TEST_F(TlsCloseNotify, ALingeringSessionPublishedToIsToldItsWritesRefusalNotAStaleError) {
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    ASSERT_NO_FATAL_FAILURE(connect_to_server(peer));
    published_to_while_it_lingers_is_told_its_writes_refusal(state, *server, peer, EXDEV, false);
}

TEST_F(TlsCloseNotify, ALingeringSessionPublishedToWithNoErrorLeftIsToldItsWritesRefusalNotACleanEnd) {
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    ASSERT_NO_FATAL_FAILURE(connect_to_server(peer));
    published_to_while_it_lingers_is_told_its_writes_refusal(state, *server, peer, 0, false);
}

TEST_F(TlsCloseNotify, ALingeringSessionPublishedToIsToldItsWritesRefusalNotAnEarlierLookupsError) {
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    ASSERT_NO_FATAL_FAILURE(connect_to_server(peer));
    published_to_while_it_lingers_is_told_its_writes_refusal(state, *server, peer, ENOENT, false);
}

// The same at the socket, where it is decided: a write after this side's close_notify is an error whatever an earlier
// call left as the last socket error...
TEST_F(TlsCloseNotify, AWriteAfterCloseNotifyFailsAndIsNoWouldBlock) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    ASSERT_TRUE(send_close_notify(client));
    qb::io::socket::set_last_errno(EWOULDBLOCK); // what a read that found nothing leaves behind
    EXPECT_EQ(client.write("x", 1), -1) << "a write after the end of the stream was taken";
    EXPECT_FALSE(qb::io::socket::not_send_error(qb::io::socket::get_last_errno()))
        << "a write OpenSSL refused reads as would-block (" << qb::io::socket::get_last_errno()
        << "): the io layer would try it again for ever";
    static_cast<void>(client.disconnect());
    const TlsEnd end = peer.read_to_end();
    EXPECT_CLEAN_END(end, "");
    client.close();
}

// ...and so is a read after the peer's close_notify was read: OpenSSL answers it at once, with no system call, and
// it is an end of stream with no error, as a plain socket reports its EOF -- never a would-block.
TEST_F(TlsCloseNotify, AReadAfterThePeersCloseNotifyIsAnEndAndNoWouldBlock) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    ASSERT_EQ(peer.close_notify(), 0);
    char       octet    = 0;
    int        got      = 0;
    const auto deadline = steady::now() + kWithinTheLinger;
    while ((got = client.read(&octet, 1)) == 0 && steady::now() < deadline)
        std::this_thread::sleep_for(1ms);
    ASSERT_EQ(got, -1) << "the client never read the peer's close_notify";
    ASSERT_NE(SSL_get_shutdown(client.ssl_handle()) & SSL_RECEIVED_SHUTDOWN, 0)
        << "the case proves nothing: the read did not end on the peer's alert";
    qb::io::socket::set_last_errno(EWOULDBLOCK); // what any read that found nothing leaves behind
    EXPECT_EQ(client.read(&octet, 1), -1);
    EXPECT_FALSE(qb::io::socket::not_recv_error(qb::io::socket::get_last_errno()))
        << "the end of the stream reads as would-block (" << qb::io::socket::get_last_errno() << "): the io layer would wait for ever";
    static_cast<void>(client.disconnect());
    client.close();
}

// ─────────────────────────────── the peer ended the session first: it is answered ───────────────────────────────
// Each side sends its close_notify before it closes its sending direction (RFC 8446 6.1), whoever was first. A peer
// that sent its own and still reads -- OpenSSL's two-step shutdown -- reads this side's alert, then the FIN.

TEST_F(TlsCloseNotify, APeersCloseNotifyIsAnswered) {
    const TlsEnd end = peer_ends_a_client(0);
    note("peer-ended (its close_notify), the client answers", end);
    EXPECT_CLEAN_END(end, "");
}

TEST_F(TlsCloseNotify, APeersCloseNotifyIsAnsweredOverTls12) {
    const TlsEnd end = peer_ends_a_client(TLS1_2_VERSION);
    note("peer-ended (its close_notify), the client answers, TLS 1.2", end);
    EXPECT_CLEAN_END(end, "");
}

TEST_F(TlsCloseNotify, ASessionAnswersItsPeersCloseNotify) {
    const TlsEnd end = peer_ends_a_session(0);
    note("peer-ended (its close_notify), the session answers", end);
    EXPECT_CLEAN_END(end, "");
}

TEST_F(TlsCloseNotify, ASessionAnswersItsPeersCloseNotifyOverTls12) {
    const TlsEnd end = peer_ends_a_session(TLS1_2_VERSION);
    note("peer-ended (its close_notify), the session answers, TLS 1.2", end);
    EXPECT_CLEAN_END(end, "");
}

// input<> has no queue: the peer's close_notify is answered by a standalone object, through end_transport...
TEST_F(TlsCloseNotify, AnInputObjectAnswersItsPeersCloseNotify) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsInput   object;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, object.transport()));
    ASSERT_NE(object.switch_protocol<NoMessage>(object), nullptr);
    object.start();
    pump(20ms);
    ASSERT_EQ(peer.close_notify(), 0);
    ASSERT_EQ(::shutdown(peer.tcp.native_handle(), QB_SD_SEND), 0);
    ASSERT_TRUE(pump_while_not([&] { return object.disconnected_events == 1u; }));
    EXPECT_EQ(closing(), 0u) << "a connection its peer ended is closed outright";
    const TlsEnd end = peer.read_to_end();
    note("input<> object, peer-ended (its close_notify), answered", end);
    EXPECT_CLEAN_END(end, "");
}

// ...and by a session, when its stream closes after its server released it.
TEST_F(TlsCloseNotify, AnInputSessionAnswersItsPeersCloseNotify) {
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    Registry   registry;
    auto       session = std::make_unique<TlsInputSession>(registry);
    ASSERT_NO_FATAL_FAILURE(accept_from(peer, session->transport()));
    ASSERT_NE(session->switch_protocol<NoMessageOf<TlsInputSession>>(*session), nullptr);
    session->start();
    pump(20ms);
    ASSERT_EQ(session->disconnected_events, 0u);
    ASSERT_EQ(peer.close_notify(), 0);
    ASSERT_EQ(::shutdown(peer.tcp.native_handle(), QB_SD_SEND), 0);
    ASSERT_TRUE(pump_while_not([&] { return registry.released == 1u; })) << "the session was never handed back";
    EXPECT_EQ(session->disconnected_events, 1u);
    session.reset(); // its owner lets it go: the stream closes the socket
    const TlsEnd end = peer.read_to_end();
    note("input<> session, peer-ended (its close_notify), answered", end);
    EXPECT_CLEAN_END(end, "");
}

// A peer that closed at once after its alert -- what most do: the answer meets a connection its peer has left. It
// costs nothing: the system takes the write and the peer's answers it with a reset nobody reads, no SIGPIPE is
// raised, the application is told the peer ended the connection, nothing is left in the thread's OpenSSL error
// queue, and both ends of the session are recorded (the session resumes: the cases below).
TEST_F(TlsCloseNotify, AnAnswerToAPeerThatClosedAtOnceCostsNothing) {
    for (const int version : {0, TLS1_2_VERSION}) {
        RawContext context{RawContext::role::server, version};
        RawPeer    peer{context, RawContext::role::server};
        TlsClient  client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
        client.start();
        pump(20ms);
        SSL *const ssl = client.transport().ssl_handle();
        ASSERT_NE(ssl, nullptr);
        const auto written = BIO_number_written(SSL_get_wbio(ssl)); // what the client wrote so far: its handshake
        ASSERT_EQ(peer.close_notify(), 0);
        const SigpipeCount sigpipes;
        peer.tcp.close(); // at once: this side's answer is written to a connection its peer has left
        ERR_clear_error();
        ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
        EXPECT_EQ(client.reason, 0) << "the peer's close_notify must read as the peer's end of the connection";
        EXPECT_EQ(ERR_peek_error(), 0ul) << "the answer left an error in the thread's queue";
        EXPECT_FALSE(client.transport().is_open());
        EXPECT_EQ(closing(), 0u);
        ASSERT_EQ(client.transport().ssl_handle(), ssl);
        EXPECT_GT(BIO_number_written(SSL_get_wbio(ssl)), written) << "the case proves nothing: no answer was written";
        EXPECT_EQ(SSL_get_shutdown(ssl), SSL_SENT_SHUTDOWN | SSL_RECEIVED_SHUTDOWN);
        pump(20ms); // the loop goes on: nothing of that connection is left to wake it
        EXPECT_EQ(sigpipes.count(), 0) << "the answer raised SIGPIPE";
    }
}

// The peer RESETS the connection: OpenSSL reads a socket error (SSL_ERROR_SYSCALL), not an end of its stream. OpenSSL 3
// keeps the session as it was, OpenSSL 4 ends it there (kSocketErrorEndsTheSession) -- either way no alert may follow
// on a connection that is gone: nothing is written into it, and no SIGPIPE is raised. By a client, a session and the
// socket alone, the reset met by a read or by a write. The socket alone asserts which of the two OpenSSL did: with 3
// what stops the alert is the end the socket recorded when it met the reset, with 4 it is OpenSSL's own state.
TEST_F(TlsCloseNotify, AClientWhosePeerResetTheConnectionWritesNothingIntoIt) {
    for (const int version : {0, TLS1_2_VERSION}) {
        RawContext context{RawContext::role::server, version};
        RawPeer    peer{context, RawContext::role::server};
        TlsClient  client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
        client.start();
        pump(20ms);
        ASSERT_NO_FATAL_FAILURE(count_write_attempts(client.transport().ssl_handle()));
        const SigpipeCount sigpipes;
        ASSERT_NO_FATAL_FAILURE(reset_connection(peer.tcp));
        ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
        EXPECT_NE(client.system_error, 0) << "the case proves nothing: the client read no reset";
        EXPECT_EQ(g_write_attempts, 0u) << "something was written into a connection its peer reset";
        EXPECT_EQ(sigpipes.count(), 0) << "a write into a connection its peer reset raised SIGPIPE";
        EXPECT_EQ(ERR_peek_error(), 0ul);
        EXPECT_FALSE(client.transport().is_open());
        EXPECT_EQ(closing(), 0u) << "a connection its peer reset is closed outright";
    }
}

TEST_F(TlsCloseNotify, ASessionWhosePeerResetTheConnectionWritesNothingIntoIt) {
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    ASSERT_NO_FATAL_FAILURE(connect_to_server(peer));
    // The session's own handshake first: over TLS 1.3 it still has its tickets to write once it has read the client's
    // Finished, and written after the count began they read as "written into a connection its peer reset".
    ASSERT_NO_FATAL_FAILURE(settle_session());
    ASSERT_EQ(server->sessions().size(), 1u);
    ASSERT_NO_FATAL_FAILURE(count_write_attempts(server->sessions().begin()->second->transport().ssl_handle()));
    const SigpipeCount sigpipes;
    ASSERT_NO_FATAL_FAILURE(reset_connection(peer.tcp));
    ASSERT_TRUE(pump_while_not([&] { return state.destroyed == 1; })) << "the session did not end on its peer's reset";
    EXPECT_EQ(state.disconnected, 1);
    EXPECT_EQ(g_write_attempts, 0u) << "something was written into a connection its peer reset";
    EXPECT_EQ(sigpipes.count(), 0) << "a write into a connection its peer reset raised SIGPIPE";
}

TEST_F(TlsCloseNotify, ASocketThatReadAResetWritesNothingMore) {
    for (const int version : {0, TLS1_2_VERSION}) {
        RawContext               context{RawContext::role::server, version};
        RawPeer                  peer{context, RawContext::role::server};
        qb::io::tcp::ssl::socket client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
        ASSERT_NO_FATAL_FAILURE(settle(peer, client));
        ASSERT_NO_FATAL_FAILURE(count_write_attempts(client.ssl_handle()));
        const SigpipeCount sigpipes;
        ASSERT_NO_FATAL_FAILURE(reset_connection(peer.tcp));
        char       octet    = 0;
        int        got      = 0;
        const auto deadline = steady::now() + kWithinTheLinger;
        while ((got = client.read(&octet, 1)) == 0 && steady::now() < deadline)
            std::this_thread::sleep_for(1ms);
        const int error = qb::io::socket::get_last_errno();
        ASSERT_EQ(got, -1) << "the socket never read the reset";
        EXPECT_FALSE(qb::io::socket::not_recv_error(error)) << "the case proves nothing: the read met no socket error";
        EXPECT_NE(error, 0) << "the read's socket error was not left for its caller";
        EXPECT_EQ(SSL_in_init(client.ssl_handle()), kSocketErrorEndsTheSession ? 1 : 0)
            << (kSocketErrorEndsTheSession ? "OpenSSL 4 kept a session it ends on a socket error"
                                           : "the case proves nothing: OpenSSL took the reset for a fatal error");
        EXPECT_FALSE(send_close_notify(client)) << "an alert was attempted after a reset";
        static_cast<void>(client.disconnect());
        EXPECT_EQ(g_write_attempts, 0u) << "something was written into a connection its peer reset";
        EXPECT_EQ(sigpipes.count(), 0) << "a write into a connection its peer reset raised SIGPIPE";
        EXPECT_EQ(ERR_peek_error(), 0ul);
        client.close();
    }
}

// A socket error the io layer reads as "try again" is not a reset: the io layer makes the call again. ENOBUFS on a
// write is one -- OpenSSL's socket BIO reports it as SSL_ERROR_SYSCALL, qb-io writes again (socket::not_send_error()).
// Whether the session goes on is OpenSSL's to say. OpenSSL 3 takes the write made again, and the stream ends whole.
// OpenSSL 4 ended the session on the error (kSocketErrorEndsTheSession): the write reports the session aborted
// (kSessionAborted), an error the io layer does not write again after -- it ends the session at once, never writes
// again for ever --; a write made all the same fails as well; nothing more is written into the connection, no alert
// either, and the peer reads the stream cut.
TEST_F(TlsCloseNotify, AWriteErrorTheIoLayerRetriesGoesOnUnlessOpenSslEndedTheSession) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    ASSERT_NO_FATAL_FAILURE(inject_once::install(client.ssl_handle(), true));
    inject_once::fail_write = ENOBUFS;
    ASSERT_EQ(client.write(LAST.data(), LAST.size()), -1) << "the case proves nothing: the write did not fail";
    ASSERT_EQ(inject_once::fail_write, 0) << "the case proves nothing: the injected error was not met";
    const int error = qb::io::socket::get_last_errno();
    EXPECT_EQ(SSL_in_init(client.ssl_handle()), kSocketErrorEndsTheSession ? 1 : 0)
        << (kSocketErrorEndsTheSession ? "OpenSSL 4 kept a session it ends on a socket error"
                                       : "OpenSSL 3 ended the session on a socket error");
    EXPECT_EQ(in_error_state(client.ssl_handle()), kSocketErrorEndsTheSession) << "OpenSSL's error state is not as the major says";
    ERR_clear_error();
    ASSERT_NO_FATAL_FAILURE(count_write_attempts(client.ssl_handle()));
    if (!kSocketErrorEndsTheSession) {
        EXPECT_TRUE(qb::io::socket::not_send_error(error)) << "the io layer would not write again (" << error << ")";
        EXPECT_EQ(client.write(LAST.data(), LAST.size()), static_cast<int>(LAST.size())) << "the write the io layer makes again failed";
        EXPECT_TRUE(send_close_notify(client)) << "a stream whose output was all written could not end whole";
        static_cast<void>(client.disconnect());
        const TlsEnd end = peer.read_to_end();
        note("ssl::socket: one write refused with ENOBUFS, written again, disconnect()", end);
        EXPECT_CLEAN_END(end, LAST);
    } else {
        EXPECT_EQ(error, kSessionAborted) << "a session OpenSSL ended on ENOBUFS was not reported aborted (" << error << ")";
        qb::io::socket::set_last_errno(EWOULDBLOCK); // what any call that found nothing leaves behind
        EXPECT_EQ(client.write(LAST.data(), LAST.size()), -1) << "a write was taken into a session OpenSSL ended";
        EXPECT_FALSE(qb::io::socket::not_send_error(qb::io::socket::get_last_errno()))
            << "a write made again failed with an error that reads as try again (" << qb::io::socket::get_last_errno() << ")";
        EXPECT_FALSE(send_close_notify(client)) << "an alert was reported into a session OpenSSL ended";
        static_cast<void>(client.disconnect());
        EXPECT_EQ(g_write_attempts, 0u) << "something was written into a session OpenSSL ended";
        EXPECT_EQ(ERR_peek_error(), 0ul);
        const TlsEnd end = peer.read_to_end();
        note("ssl::socket: one write refused with ENOBUFS, the session ended by OpenSSL, disconnect()", end);
        EXPECT_EQ(end.received, "") << "the peer read bytes of a write OpenSSL refused";
        EXPECT_TRUE(end.unexpected_eof()) << "a session OpenSSL ended was not ended as a cut stream: " << end.text();
    }
    client.close();
}

// A handshake message in flight puts OpenSSL in init without ending anything: a peer's KeyUpdate request is answered
// with this side's next write. A socket error the io layer writes again after, met by that write, ends nothing -- with
// OpenSSL 3 and with OpenSSL 4 alike (measured: 3.5.7, 3.5.9, 3.6.3, 4.1.0), unlike the same error on an idle
// OpenSSL 4 session --: the write made again goes on and the stream ends whole. Being in init is not being ended, and
// the session must not be reported aborted for it.
TEST_F(TlsCloseNotify, AWriteErrorWhileAKeyUpdateIsAnsweredGoesOn) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    ASSERT_EQ(SSL_version(client.ssl_handle()), TLS1_3_VERSION) << "the case proves nothing: no KeyUpdate before TLS 1.3";
    ASSERT_EQ(SSL_key_update(peer.ssl, SSL_KEY_UPDATE_REQUESTED), 1);
    ASSERT_TRUE(peer.write("k")); // the request leaves with it
    char       octet    = 0;
    int        got      = 0;
    const auto deadline = steady::now() + kWithinTheLinger;
    while ((got = client.read(&octet, 1)) == 0 && steady::now() < deadline)
        std::this_thread::sleep_for(1ms);
    ASSERT_EQ(got, 1) << "the client never read the octet behind the KeyUpdate request";
    ASSERT_NO_FATAL_FAILURE(inject_once::install(client.ssl_handle(), true));
    inject_once::fail_write = ENOBUFS;
    ASSERT_EQ(client.write(LAST.data(), LAST.size()), -1) << "the case proves nothing: the write did not fail";
    ASSERT_EQ(inject_once::fail_write, 0) << "the case proves nothing: the injected error was not met";
    const int error = qb::io::socket::get_last_errno();
    ASSERT_EQ(SSL_in_init(client.ssl_handle()), 1) << "the case proves nothing: no handshake message was in flight";
    // Measured to keep the session with both majors: a library that ends it here fails the case on purpose.
    ASSERT_FALSE(in_error_state(client.ssl_handle())) << "the case proves nothing: OpenSSL ended the session";
    EXPECT_TRUE(qb::io::socket::not_send_error(error)) << "a session OpenSSL keeps was reported ended (" << error << ")";
    EXPECT_EQ(client.write(LAST.data(), LAST.size()), static_cast<int>(LAST.size())) << "the write the io layer makes again failed";
    EXPECT_TRUE(send_close_notify(client)) << "a stream whose output was all written could not end whole";
    static_cast<void>(client.disconnect());
    const TlsEnd end = peer.read_to_end();
    note("ssl::socket: a KeyUpdate answered, one write refused with ENOBUFS, written again, disconnect()", end);
    EXPECT_CLEAN_END(end, LAST);
    client.close();
}

// ...and a read, while a renegotiation the peer asked for is answered (TLS 1.2): the client's read sent its ClientHello
// and waits in init for the ServerHello when a socket error the io layer reads again after meets it. Whether that ends
// the session is OpenSSL's state to say (measured: OpenSSL 3 keeps it, 3.5.7, 3.5.9 and 3.6.3; OpenSSL 4.1.0 ends it),
// and the socket follows it: a session kept goes on -- the read made again completes the renegotiation and the stream
// ends whole --, a session ended is reported aborted and the peer reads it cut. Which one the library did is printed.
TEST_F(TlsCloseNotify, AReadErrorWhileARenegotiationIsAnsweredFollowsOpenSsl) {
    RawContext               context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1) << "the peer could not ask for a renegotiation";
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent"; // sent; its ClientHello awaited
    char       octet    = 0;
    const auto deadline = steady::now() + kWithinTheLinger;
    while (!SSL_in_init(client.ssl_handle()) && steady::now() < deadline) {
        ASSERT_EQ(client.read(&octet, 1), 0) << "the client read something other than the HelloRequest";
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_EQ(SSL_in_init(client.ssl_handle()), 1) << "the case proves nothing: the client never answered the request";
    ASSERT_NO_FATAL_FAILURE(inject_once::install(client.ssl_handle(), false));
    inject_once::fail_read = EINTR;
    ASSERT_EQ(client.read(&octet, 1), -1) << "the case proves nothing: the read did not fail";
    ASSERT_EQ(inject_once::fail_read, 0) << "the case proves nothing: the injected error was not met";
    const int  error = qb::io::socket::get_last_errno();
    const bool ended = in_error_state(client.ssl_handle());
    std::cout << "[  OPENSSL ] " << OpenSSL_version(OPENSSL_VERSION) << ": a read error in a renegotiation "
              << (ended ? "ended the session" : "kept the session") << '\n';
    if (!kSocketErrorEndsTheSession) {
        EXPECT_FALSE(ended) << "OpenSSL 3 ended a session in a renegotiation";
    }
    if (!ended) {
        EXPECT_TRUE(qb::io::socket::not_recv_error(error)) << "a session OpenSSL keeps was reported ended (" << error << ")";
        // The renegotiation completes as the two sides read: the client's reads made again, the peer's reads.
        char       sink    = 0;
        const auto settled = steady::now() + kWithinTheLinger;
        while ((SSL_in_init(client.ssl_handle()) || SSL_in_init(peer.ssl)) && steady::now() < settled) {
            static_cast<void>(client.read(&octet, 1));
            ERR_clear_error();
            static_cast<void>(SSL_read(peer.ssl, &sink, 1));
            std::this_thread::sleep_for(1ms);
        }
        ASSERT_EQ(SSL_in_init(client.ssl_handle()), 0) << "the renegotiation never completed on the client";
        ASSERT_EQ(SSL_in_init(peer.ssl), 0) << "the renegotiation never completed on the peer";
        ASSERT_TRUE(peer.write("z"));
        int        got  = 0;
        const auto read = steady::now() + kWithinTheLinger;
        while ((got = client.read(&octet, 1)) == 0 && steady::now() < read)
            std::this_thread::sleep_for(1ms);
        EXPECT_EQ(got, 1) << "the session did not go on after the renegotiation";
        EXPECT_EQ(octet, 'z');
        EXPECT_TRUE(send_close_notify(client)) << "a stream whose output was all written could not end whole";
        static_cast<void>(client.disconnect());
        const TlsEnd end = peer.read_to_end();
        note("ssl::socket: a renegotiation answered, one read refused with EINTR, read again, disconnect()", end);
        EXPECT_CLEAN_END(end, "");
    } else {
        EXPECT_EQ(error, kSessionAborted) << "a session OpenSSL ended on EINTR was not reported aborted (" << error << ")";
        qb::io::socket::set_last_errno(EWOULDBLOCK);
        EXPECT_EQ(client.read(&octet, 1), -1) << "the case proves nothing: OpenSSL answered a read of a session it ended";
        static_cast<void>(client.disconnect());
        const TlsEnd end = peer.read_to_end();
        note("ssl::socket: a renegotiation answered, one read refused with EINTR, the session ended by OpenSSL", end);
        EXPECT_NE(end.error, SSL_ERROR_WANT_READ) << "the peer read no end of the connection: " << end.text();
        EXPECT_FALSE(end.clean()) << "a session OpenSSL ended was ended as a whole stream: " << end.text();
    }
    client.close();
}

// ...and a read that fails on its own WRITE: the read that takes the peer's HelloRequest answers it with this side's
// ClientHello, and a socket error the io layer reads again after (an EINTR the write is failed with) meets that write,
// in init. Being in init is not being ended: the socket follows OpenSSL's state, as above -- a session kept goes on,
// the read made again sends the ClientHello and the renegotiation completes; a session ended is reported aborted.
// Measured: OpenSSL 3 keeps it (3.5.7, 3.5.9, 3.6.3), and OpenSSL 4.1.0 too -- unlike a receive's error, above --;
// which one the library did is printed.
TEST_F(TlsCloseNotify, AReadWhoseRenegotiationWriteFailsFollowsOpenSsl) {
    RawContext               context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1) << "the peer could not ask for a renegotiation";
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent"; // sent; its ClientHello awaited
    ASSERT_NO_FATAL_FAILURE(inject_once::install(client.ssl_handle(), true));
    inject_once::fail_write = EINTR;
    char       octet        = 0;
    int        got          = 0;
    const auto deadline     = steady::now() + kWithinTheLinger;
    while ((got = client.read(&octet, 1)) == 0 && inject_once::fail_write != 0 && steady::now() < deadline)
        std::this_thread::sleep_for(1ms);
    ASSERT_EQ(got, -1) << "the case proves nothing: the read did not fail";
    ASSERT_EQ(inject_once::fail_write, 0) << "the case proves nothing: the read wrote no ClientHello";
    const int  error = qb::io::socket::get_last_errno();
    const bool ended = in_error_state(client.ssl_handle());
    std::cout << "[  OPENSSL ] " << OpenSSL_version(OPENSSL_VERSION) << ": a write error in a read answering a renegotiation "
              << (ended ? "ended the session" : "kept the session") << '\n';
    if (!kSocketErrorEndsTheSession) {
        EXPECT_FALSE(ended) << "OpenSSL 3 ended a session in a renegotiation";
    }
    if (!ended) {
        EXPECT_EQ(SSL_in_init(client.ssl_handle()), 1) << "the renegotiation is no longer in progress";
        EXPECT_TRUE(qb::io::socket::not_recv_error(error)) << "a session OpenSSL keeps was reported ended (" << error << ")";
        // The renegotiation completes as the two sides read: the client's reads made again, the peer's reads.
        char       sink    = 0;
        const auto settled = steady::now() + kWithinTheLinger;
        while ((SSL_in_init(client.ssl_handle()) || SSL_in_init(peer.ssl)) && steady::now() < settled) {
            static_cast<void>(client.read(&octet, 1));
            ERR_clear_error();
            static_cast<void>(SSL_read(peer.ssl, &sink, 1));
            std::this_thread::sleep_for(1ms);
        }
        ASSERT_EQ(SSL_in_init(client.ssl_handle()), 0) << "the renegotiation never completed on the client";
        ASSERT_EQ(SSL_in_init(peer.ssl), 0) << "the renegotiation never completed on the peer";
        ASSERT_TRUE(peer.write("z"));
        got             = 0;
        const auto read = steady::now() + kWithinTheLinger;
        while ((got = client.read(&octet, 1)) == 0 && steady::now() < read)
            std::this_thread::sleep_for(1ms);
        EXPECT_EQ(got, 1) << "the session did not go on after the renegotiation";
        EXPECT_EQ(octet, 'z');
        EXPECT_TRUE(send_close_notify(client)) << "a stream whose output was all written could not end whole";
        static_cast<void>(client.disconnect());
        const TlsEnd end = peer.read_to_end();
        note("ssl::socket: a renegotiation answered, its ClientHello refused with EINTR, read again, disconnect()", end);
        EXPECT_CLEAN_END(end, "");
    } else {
        EXPECT_EQ(error, kSessionAborted) << "a session OpenSSL ended on EINTR was not reported aborted (" << error << ")";
        qb::io::socket::set_last_errno(EWOULDBLOCK);
        EXPECT_EQ(client.read(&octet, 1), -1) << "the case proves nothing: OpenSSL answered a read of a session it ended";
        static_cast<void>(client.disconnect());
        const TlsEnd end = peer.read_to_end();
        note("ssl::socket: a renegotiation answered, its ClientHello refused with EINTR, the session ended by OpenSSL", end);
        EXPECT_NE(end.error, SSL_ERROR_WANT_READ) << "the peer read no end of the connection: " << end.text();
        EXPECT_FALSE(end.clean()) << "a session OpenSSL ended was ended as a whole stream: " << end.text();
    }
    client.close();
}

/// How the peer reads the end of a connection this side shuts down, or closes, with input it never read and no alert
/// sent: a FIN on Linux and macOS -- its OpenSSL reads an unexpected EOF -- and a reset on Windows (measured: the
/// at-once close with input unread above, `SSL_ERROR_SYSCALL` and 10054, and
/// `TCPSocket.AShutdownOfBothDirectionsWithInputUnreadEndsAsTheSystemsOwn`).
static bool
cut_with_input_unread(TlsEnd const &end) {
#if defined(_WIN32)
    return end.error == SSL_ERROR_SYSCALL && end.tcp_error != 0;
#else
    return end.unexpected_eof();
#endif
}

// ...and so is an EINTR OpenSSL reports on a read (its socket BIO takes a real one for "try again" itself and reports
// SSL_ERROR_WANT_READ: this is the contract of the layer, kept the same both ways). OpenSSL 3: the read made again
// delivers. OpenSSL 4: the read reports the session aborted, and a read made all the same fails as well.
TEST_F(TlsCloseNotify, AReadErrorTheIoLayerRetriesGoesOnUnlessOpenSslEndedTheSession) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    ASSERT_NO_FATAL_FAILURE(inject_once::install(client.ssl_handle(), false));
    ASSERT_TRUE(peer.write("y"));
    // Read once the record is here, as the io layer reads: with OpenSSL 4 it is never read, and how the peer reads the
    // end must not depend on whether the record reached this side before the shutdown below.
    ASSERT_GT(qb::io::socket::handle_read_ready(client.native_handle(), 5s), 0) << "the peer's record never arrived";
    inject_once::fail_read = EINTR;
    char octet             = 0;
    ASSERT_EQ(client.read(&octet, 1), -1) << "the case proves nothing: the read did not fail";
    ASSERT_EQ(inject_once::fail_read, 0) << "the case proves nothing: the injected error was not met";
    const int error = qb::io::socket::get_last_errno();
    EXPECT_EQ(SSL_in_init(client.ssl_handle()), kSocketErrorEndsTheSession ? 1 : 0)
        << (kSocketErrorEndsTheSession ? "OpenSSL 4 kept a session it ends on a socket error"
                                       : "OpenSSL 3 ended the session on a socket error");
    EXPECT_EQ(in_error_state(client.ssl_handle()), kSocketErrorEndsTheSession) << "OpenSSL's error state is not as the major says";
    if (!kSocketErrorEndsTheSession) {
        EXPECT_TRUE(qb::io::socket::not_recv_error(error)) << "the io layer would not read again (" << error << ")";
        int        got      = 0;
        const auto deadline = steady::now() + kWithinTheLinger;
        while ((got = client.read(&octet, 1)) == 0 && steady::now() < deadline)
            std::this_thread::sleep_for(1ms);
        EXPECT_EQ(got, 1) << "the read the io layer makes again failed";
        EXPECT_EQ(octet, 'y');
        EXPECT_TRUE(send_close_notify(client)) << "a stream whose output was all written could not end whole";
        static_cast<void>(client.disconnect());
        const TlsEnd end = peer.read_to_end();
        note("ssl::socket: one read refused with EINTR, read again, disconnect()", end);
        EXPECT_CLEAN_END(end, "");
    } else {
        EXPECT_EQ(error, kSessionAborted) << "a session OpenSSL ended on EINTR was not reported aborted (" << error << ")";
        qb::io::socket::set_last_errno(EWOULDBLOCK); // what any read that found nothing leaves behind
        EXPECT_EQ(client.read(&octet, 1), -1) << "a read was answered from a session OpenSSL ended";
        EXPECT_FALSE(qb::io::socket::not_recv_error(qb::io::socket::get_last_errno()))
            << "a read made again failed with an error that reads as try again (" << qb::io::socket::get_last_errno() << ")";
        ASSERT_NO_FATAL_FAILURE(count_write_attempts(client.ssl_handle()));
        EXPECT_FALSE(send_close_notify(client)) << "an alert was reported into a session OpenSSL ended";
        static_cast<void>(client.disconnect());
        EXPECT_EQ(g_write_attempts, 0u) << "something was written into a session OpenSSL ended";
        EXPECT_EQ(ERR_peek_error(), 0ul);
        const TlsEnd end = peer.read_to_end();
        note("ssl::socket: one read refused with EINTR, the session ended by OpenSSL, disconnect()", end);
        EXPECT_TRUE(cut_with_input_unread(end)) << "a session OpenSSL ended was not ended as a cut stream: " << end.text();
    }
    client.close();
}

// The same through the io layer, where "try again" decides whether a session is ever released: a client whose read
// fails once with an error the io layer reads again after. OpenSSL 3: the read made again delivers the message and the
// session goes on. OpenSSL 4: the session is over, and the client is released at once with the session reported
// aborted -- its descriptor stays readable (the peer's bytes are still in it), so a failure that read as "try again"
// would be read again on every loop pass.
TEST_F(TlsCloseNotify, AClientWhoseReadFailsOnceGoesOnUnlessOpenSslEndedTheSession) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsClient  client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    ASSERT_NO_FATAL_FAILURE(settle_started(peer, client)); // what the handshake left for it read: the next read is hello's
    ASSERT_NO_FATAL_FAILURE(inject_once::install(client.transport().ssl_handle(), false));
    inject_once::fail_read = EINTR;
    ASSERT_TRUE(peer.write("hello\n"));
    if (!kSocketErrorEndsTheSession) {
        ASSERT_TRUE(pump_while_not([&] { return client.messages == 2u; })) << "the message after the read made again was never delivered";
        EXPECT_EQ(inject_once::fail_read, 0) << "the case proves nothing: no read failed";
        EXPECT_EQ(client.disconnected_events, 0u) << "a read the io layer makes again ended the session";
        client.disconnect();
        ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
        const TlsEnd end = peer.read_to_end();
        EXPECT_CLEAN_END(end, "");
    } else {
        EXPECT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }, kWithinTheLinger))
            << "the client was never released: its read is made again and again";
        EXPECT_EQ(inject_once::fail_read, 0) << "the case proves nothing: no read failed";
        EXPECT_EQ(client.messages, 1u) << "hello was delivered: the settling line alone was";
        EXPECT_EQ(client.system_error, kSessionAborted) << "the session was not reported aborted (" << client.system_error << ")";
        const TlsEnd end = peer.read_to_end();
        note("client, one read refused with EINTR, the session ended by OpenSSL, system error " + std::to_string(client.system_error), end);
        EXPECT_TRUE(cut_with_input_unread(end)) << "a session OpenSSL ended was not ended as a cut stream: " << end.text();
    }
}

// ...and whose write fails once (ENOBUFS): OpenSSL 3 writes it again and the peer reads it; OpenSSL 4 ended the session,
// and the client is released at once with the session reported aborted, nothing written, the peer reading the stream cut.
TEST_F(TlsCloseNotify, AClientWhoseWriteFailsOnceGoesOnUnlessOpenSslEndedTheSession) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsClient  client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    // what the handshake left for it read (TLS 1.3's tickets): OpenSSL 4 ends the session at the injected failure, and
    // the close that follows is at once -- with the tickets unread it would be a reset, not the cut stream asserted
    ASSERT_NO_FATAL_FAILURE(settle_started(peer, client));
    ASSERT_NO_FATAL_FAILURE(inject_once::install(client.transport().ssl_handle(), true));
    inject_once::fail_write = ENOBUFS;
    client.publish(LAST);
    if (!kSocketErrorEndsTheSession) {
        ASSERT_TRUE(pump_while_not([&] { return client.queued() == 0u; })) << "the write made again never left";
        EXPECT_EQ(inject_once::fail_write, 0) << "the case proves nothing: no write failed";
        EXPECT_EQ(client.disconnected_events, 0u) << "a write the io layer makes again ended the session";
        client.disconnect();
        ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
        const TlsEnd end = peer.read_to_end();
        EXPECT_CLEAN_END(end, LAST);
    } else {
        EXPECT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }, kWithinTheLinger))
            << "the client was never released: its write is made again and again";
        EXPECT_EQ(inject_once::fail_write, 0) << "the case proves nothing: no write failed";
        EXPECT_EQ(client.system_error, kSessionAborted) << "the session was not reported aborted (" << client.system_error << ")";
        const TlsEnd end = peer.read_to_end();
        note("client, one write refused with ENOBUFS, the session ended by OpenSSL, system error " + std::to_string(client.system_error), end);
        EXPECT_EQ(end.received, "") << "the peer read bytes of a write OpenSSL refused";
        EXPECT_TRUE(end.unexpected_eof()) << "a session OpenSSL ended was not ended as a cut stream: " << end.text();
    }
}

// The reset met by a write: the write fails (and, unless the process ignores it, raises SIGPIPE itself, as any write
// into a reset connection does -- that is not the close's doing, and not counted here); nothing is written after it.
TEST_F(TlsCloseNotify, ASocketThatWroteIntoAResetWritesNothingMore) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    ASSERT_NO_FATAL_FAILURE(reset_connection(peer.tcp));
    int        got      = 0;
    const auto deadline = steady::now() + kWithinTheLinger;
    while ((got = client.write(LAST.data(), LAST.size())) >= 0 && steady::now() < deadline)
        std::this_thread::sleep_for(5ms); // a write the system took before the reset arrived
    ASSERT_EQ(got, -1) << "the socket never refused a write after its peer reset the connection";
    EXPECT_EQ(SSL_in_init(client.ssl_handle()), kSocketErrorEndsTheSession ? 1 : 0)
        << (kSocketErrorEndsTheSession ? "OpenSSL 4 kept a session it ends on a socket error"
                                       : "the case proves nothing: OpenSSL took the reset for a fatal error");
    ERR_clear_error(); // what the failed write left there is the write's: the close must add nothing
    ASSERT_NO_FATAL_FAILURE(count_write_attempts(client.ssl_handle()));
    const SigpipeCount sigpipes;
    EXPECT_FALSE(send_close_notify(client)) << "an alert was attempted after a reset";
    static_cast<void>(client.disconnect());
    EXPECT_EQ(g_write_attempts, 0u) << "something was written into a connection its peer reset";
    EXPECT_EQ(sigpipes.count(), 0) << "a write into a connection its peer reset raised SIGPIPE";
    EXPECT_EQ(ERR_peek_error(), 0ul);
    client.close();
}

// A peer that ended the session while this side still had output queued: the output is dropped, the stream is cut,
// and the answer is withheld -- the alert says the stream is whole.
TEST_F(TlsCloseNotify, APeersCloseNotifyIsNotAnsweredWhenOutputIsDropped) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsClient  client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    client.publish(std::string(CUT, 'c')); // more than one pass writes; the socket has room for an alert
    ASSERT_EQ(peer.close_notify(), 0);
    ASSERT_EQ(::shutdown(peer.tcp.native_handle(), QB_SD_SEND), 0);
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
    EXPECT_NE(client.queued(), 0u) << "the case proves nothing: nothing was left queued";
    const TlsEnd end = peer.read_to_end();
    note("peer-ended (its close_notify), output still queued", end);
    EXPECT_LT(end.received.size(), CUT) << "the case proves nothing: everything queued was written";
    EXPECT_FALSE(end.clean()) << "a stream cut short was ended as a whole one: " << end.text();
}

// ...and so is it when the output is queued by on(event::disconnected&&) itself: the stream is judged again after it.
TEST_F(TlsCloseNotify, APeersCloseNotifyIsNotAnsweredWhenTheHookQueuesOutput) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsClient  client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.disconnected_hook = [](TlsClient &self) {
        self.out() << LAST;
    };
    client.start();
    pump(20ms);
    ASSERT_EQ(peer.close_notify(), 0);
    ASSERT_EQ(::shutdown(peer.tcp.native_handle(), QB_SD_SEND), 0);
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
    EXPECT_EQ(client.queued(), LAST.size()) << "the case proves nothing: the hook queued nothing";
    const TlsEnd end = peer.read_to_end();
    note("peer-ended (its close_notify), the hook queues output", end);
    EXPECT_TRUE(end.received.empty());
    EXPECT_FALSE(end.clean()) << "a stream cut short was ended as a whole one: " << end.text();
}

// The peer's bare EOF -- no close_notify -- is a fatal error for OpenSSL 3: it holds no session to end, and nothing
// that says the stream is whole is written.
TEST_F(TlsCloseNotify, APeersBareEofIsNotAnswered) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsClient  client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    ASSERT_EQ(::shutdown(peer.tcp.native_handle(), QB_SD_SEND), 0);
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
    const TlsEnd end = peer.read_to_end();
    note("peer-ended (its bare EOF)", end);
    EXPECT_FALSE(end.clean()) << "a close_notify answered an end of stream with no alert: " << end.text();
}

// ─────────────────────────────── a session extracted with output queued ───────────────────────────────
// io_handler::extractSession() gives the transport to another owner; what the session still had queued dies with the
// session. Those octets are missing from the middle of the stream: it goes on, and its end must not say it is whole.

TEST_F(TlsCloseNotify, ASessionExtractedWithOutputQueuedLeavesAStreamThatEndsWithoutAlert) {
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    ASSERT_NO_FATAL_FAILURE(connect_to_server(peer));
    ASSERT_TRUE(peer.write("hold\n"));
    ASSERT_TRUE(pump_while_not([&] { return state.held != 0; })) << "the session never queued its reply";
    ASSERT_EQ(server->sessions().size(), 1u);
    const auto id = server->sessions().begin()->first;
    ASSERT_NE(server->sessions().begin()->second->out().size(), 0u) << "the case proves nothing: nothing is queued";
    auto [extracted, found] = server->extractSession(id);
    ASSERT_TRUE(found);
    EXPECT_EQ(state.destroyed, 1) << "the session outlived its extraction";
    qb::io::tcp::ssl::socket owner;
    owner = std::move(extracted); // the mark travels with the socket, by construction and by assignment
    ASSERT_TRUE(owner.is_open());
    ASSERT_EQ(owner.write(LAST.data(), LAST.size()), static_cast<int>(LAST.size())) << "the stream must go on under its next owner";
    static_cast<void>(owner.disconnect());
    const TlsEnd end = peer.read_to_end();
    note("session extracted with output queued, its next owner disconnect()s", end);
    EXPECT_LT(end.received.size(), CUT) << "the case proves nothing: everything the session queued was written";
    EXPECT_FALSE(end.clean()) << "a stream with octets missing was ended as a whole one: " << end.text();
    owner.close();
}

// ...and with nothing queued the stream is whole: its next owner ends it with the alert.
TEST_F(TlsCloseNotify, ASessionExtractedWithNothingQueuedLeavesAStreamThatEndsWhole) {
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    ASSERT_NO_FATAL_FAILURE(connect_to_server(peer));
    ASSERT_NO_FATAL_FAILURE(settle_session()); // its handshake complete: the socket its next owner gets takes a write
    ASSERT_EQ(server->sessions().size(), 1u);
    const auto id = server->sessions().begin()->first;
    ASSERT_EQ(server->sessions().begin()->second->out().size(), 0u);
    auto [extracted, found] = server->extractSession(id);
    ASSERT_TRUE(found);
    ASSERT_EQ(extracted.write(LAST.data(), LAST.size()), static_cast<int>(LAST.size()));
    static_cast<void>(extracted.disconnect());
    const TlsEnd end = peer.read_to_end();
    note("session extracted with nothing queued, its next owner disconnect()s", end);
    EXPECT_CLEAN_END(end, LAST);
    extracted.close();
}

// A session whose extracted hook empties its queue: what was queued when the extraction began dies with the session
// all the same -- the queue is read before the hook as well as after it.
TEST_F(TlsCloseNotify, ASessionWhoseExtractedHookEmptiesItsQueueLeavesAStreamThatEndsWithoutAlert) {
    state.clear_on_extract = true;
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    ASSERT_NO_FATAL_FAILURE(connect_to_server(peer));
    ASSERT_TRUE(peer.write("hold\n"));
    ASSERT_TRUE(pump_while_not([&] { return state.held != 0; })) << "the session never queued its reply";
    ASSERT_EQ(server->sessions().size(), 1u);
    const auto id      = server->sessions().begin()->first;
    auto       session = server->sessions().begin()->second;
    ASSERT_NE(session->out().size(), 0u) << "the case proves nothing: nothing is queued";
    auto [extracted, found] = server->extractSession(id);
    ASSERT_TRUE(found);
    EXPECT_EQ(state.extracted, 1) << "the session's extracted hook did not run";
    EXPECT_EQ(session->out().size(), 0u) << "the case proves nothing: the hook left the queue as it was";
    session.reset();
    ASSERT_EQ(extracted.write(LAST.data(), LAST.size()), static_cast<int>(LAST.size())) << "the stream must go on";
    static_cast<void>(extracted.disconnect());
    const TlsEnd end = peer.read_to_end();
    note("session extracted with output queued, its hook empties the queue, its next owner disconnect()s", end);
    EXPECT_LT(end.received.size(), CUT) << "the case proves nothing: everything the session queued was written";
    EXPECT_FALSE(end.clean()) << "a stream with octets missing was ended as a whole one: " << end.text();
    extracted.close();
}

// ...and so it does when that hook queues output: it dies with the session too, the queue is read after the hook.
TEST_F(TlsCloseNotify, ASessionWhoseExtractedHookQueuesOutputLeavesAStreamThatEndsWithoutAlert) {
    state.queue_on_extract = true;
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    ASSERT_NO_FATAL_FAILURE(connect_to_server(peer));
    ASSERT_NO_FATAL_FAILURE(settle_session()); // its handshake complete: the socket its next owner gets takes a write
    ASSERT_EQ(server->sessions().size(), 1u);
    const auto id      = server->sessions().begin()->first;
    auto       session = server->sessions().begin()->second;
    ASSERT_EQ(session->out().size(), 0u);
    auto [extracted, found] = server->extractSession(id);
    ASSERT_TRUE(found);
    EXPECT_EQ(state.extracted, 1) << "the session's extracted hook did not run";
    EXPECT_EQ(session->out().size(), LAST.size()) << "the case proves nothing: the hook queued nothing";
    session.reset();
    ASSERT_EQ(extracted.write(LAST.data(), LAST.size()), static_cast<int>(LAST.size())) << "the stream must go on";
    static_cast<void>(extracted.disconnect());
    const TlsEnd end = peer.read_to_end();
    note("session extracted, its hook queues output, its next owner disconnect()s", end);
    EXPECT_EQ(end.received, LAST) << "the case proves nothing: what the hook queued was written";
    EXPECT_FALSE(end.clean()) << "a stream with octets missing was ended as a whole one: " << end.text();
    extracted.close();
}

// The mark is one session's: the socket's next connection starts without it.
TEST_F(TlsCloseNotify, ASocketMarkedCutEndsWithoutAlertAndItsNextConnectionEndsWhole) {
    RawContext               context{RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    {
        RawPeer peer{context, RawContext::role::server};
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
        ASSERT_NO_FATAL_FAILURE(settle(peer, client));
        ASSERT_TRUE(mark_cut(client)) << "this tree cannot mark a stream cut";
        ASSERT_EQ(client.write(LAST.data(), LAST.size()), static_cast<int>(LAST.size())) << "a stream marked cut goes on";
        EXPECT_FALSE(send_close_notify(client)) << "a stream marked cut said it was whole";
        static_cast<void>(client.disconnect());
        const TlsEnd end = peer.read_to_end();
        note("ssl::socket marked cut, disconnect()", end);
        EXPECT_EQ(end.received, LAST);
        EXPECT_FALSE(end.clean()) << "a stream marked cut was ended as a whole one: " << end.text();
        client.close();
    }
    RawPeer peer{context, RawContext::role::server};
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    static_cast<void>(client.disconnect());
    const TlsEnd end = peer.read_to_end();
    note("the same socket's next connection, disconnect()", end);
    EXPECT_CLEAN_END(end, "");
    client.close();
}

// ...and so does another SSL handle given to the socket: the mark is the session's.
TEST_F(TlsCloseNotify, ASocketGivenAnotherSslHandleStartsWithoutTheMark) {
    RawContext          context{RawContext::role::server};
    RawContext          ours{RawContext::role::client};
    RawPeer             peer{context, RawContext::role::server};
    qb::io::tcp::socket plain;
    ASSERT_EQ(plain.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
    ASSERT_EQ(listener.accept(peer.tcp), qb::io::SocketStatus::Done);
    qb::io::tcp::ssl::socket client(nullptr, plain);
    ASSERT_TRUE(mark_cut(client)) << "this tree cannot mark a stream cut";
    SSL *const handle = SSL_new(ours.ctx);
    ASSERT_NE(handle, nullptr);
    SSL_set_connect_state(handle);
    client.init(handle); // owned by the socket from here
    ASSERT_EQ(client.set_nonblocking(true), 0);
    ASSERT_NO_FATAL_FAILURE(peer.attach());
    const auto deadline = steady::now() + kWithinTheLinger;
    for (;;) {
        const int ours_step = client.handshake_status();
        const int theirs    = peer.handshake_step();
        ASSERT_GE(ours_step, 0);
        ASSERT_GE(theirs, 0);
        if (ours_step == 1 && theirs == 1)
            break;
        ASSERT_LT(steady::now(), deadline) << "the handshake did not complete";
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    static_cast<void>(client.disconnect());
    const TlsEnd end = peer.read_to_end();
    note("another SSL handle on a socket that was marked cut, disconnect()", end);
    EXPECT_CLEAN_END(end, "");
    client.close();
}

// An SSL object in OpenSSL's own quiet-shutdown mode -- the application's choice, on its handle or its context --
// records both ends and writes nothing: close_notify() says so.
TEST_F(TlsCloseNotify, AnSslObjectInOpenSslsQuietModeSendsNothingAndSaysSo) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    SSL_set_quiet_shutdown(client.ssl_handle(), 1);
    EXPECT_FALSE(send_close_notify(client)) << "an alert OpenSSL did not write was reported as sent";
    static_cast<void>(client.disconnect());
    const TlsEnd end = peer.read_to_end();
    note("OpenSSL's quiet-shutdown mode, close_notify(), disconnect()", end);
    EXPECT_FALSE(end.clean()) << end.text();
    client.close();
}

// ─────────────────────────────── when none is sent ───────────────────────────────

// Output this side drops is a stream it cut. A standalone object that disconnects with output queued: the peer reads
// what TLS was given -- nothing here -- and an end with no alert.
TEST_F(TlsCloseNotify, AClientThatDropsQueuedOutputSendsNoCloseNotify) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsClient  client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    ASSERT_EQ(client.disconnected_events, 0u) << "the case proves nothing: the client ended before it queued anything";
    client.publish(std::string(CUT, 'c')); // queued in the object, never handed to TLS:
    client.disconnect();                   // the dispatch this feeds disposes before any write
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
    EXPECT_EQ(client.reason, 1) << "the case proves nothing: the client's own disconnect() did not end the connection";
    const TlsEnd end = peer.read_to_end();
    note("client disconnect() with output queued", end);
    EXPECT_LT(end.received.size(), CUT) << "the case proves nothing: everything queued was written";
    EXPECT_FALSE(end.clean()) << "a stream cut short was ended as a whole one: " << end.text();
    EXPECT_TRUE(end.unexpected_eof()) << end.text();
}

// What was queued is read BEFORE on(event::disconnected&&) runs: a hook that clears the queue -- what a reconnecting
// client does with the bytes of a dead connection -- drops that output all the same.
TEST_F(TlsCloseNotify, AClientWhoseHookClearsItsQueueSendsNoCloseNotify) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsClient  client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.disconnected_hook = [](TlsClient &self) {
        self.out().reset();
    };
    client.start();
    pump(20ms);
    ASSERT_EQ(client.disconnected_events, 0u) << "the case proves nothing: the client ended before it queued anything";
    client.publish(std::string(CUT, 'c'));
    client.disconnect();
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
    EXPECT_EQ(client.queued(), 0u) << "the case proves nothing: the hook left the queue as it was";
    const TlsEnd end = peer.read_to_end();
    note("client disconnect(), its hook clears the queue", end);
    EXPECT_LT(end.received.size(), CUT) << "the case proves nothing: everything queued was written";
    EXPECT_FALSE(end.clean()) << "a stream cut short was ended as a whole one: " << end.text();
}

// The stream is judged before the hook runs: a hook that closes the transport itself -- ssl::socket::disconnect()
// ends a TLS stream with the alert -- finds a stream already ended without one.
TEST_F(TlsCloseNotify, AClientWhoseHookClosesItsTransportWithOutputQueuedSendsNoCloseNotify) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsClient  client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.disconnected_hook = [](TlsClient &self) {
        static_cast<void>(self.transport().disconnect());
    };
    client.start();
    pump(20ms);
    ASSERT_EQ(client.disconnected_events, 0u) << "the case proves nothing: the client ended before it queued anything";
    client.publish(std::string(CUT, 'c'));
    client.disconnect();
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
    EXPECT_NE(client.queued(), 0u) << "the case proves nothing: nothing was left queued";
    const TlsEnd end = peer.read_to_end();
    note("client disconnect() with output queued, its hook closes the transport", end);
    EXPECT_LT(end.received.size(), CUT) << "the case proves nothing: everything queued was written";
    EXPECT_FALSE(end.clean()) << "a stream cut short was ended as a whole one: " << end.text();
}

// ...and output a hook queues is dropped too: it is read again after the hook.
TEST_F(TlsCloseNotify, AClientWhoseHookQueuesOutputSendsNoCloseNotify) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsClient  client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.disconnected_hook = [](TlsClient &self) {
        self.out() << LAST;
    };
    client.start();
    pump(20ms);
    ASSERT_EQ(client.disconnected_events, 0u);
    client.disconnect();
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
    EXPECT_EQ(client.queued(), LAST.size()) << "the case proves nothing: the hook queued nothing";
    const TlsEnd end = peer.read_to_end();
    note("client disconnect(), its hook queues output", end);
    EXPECT_TRUE(end.received.empty());
    EXPECT_FALSE(end.clean()) << "a stream cut short was ended as a whole one: " << end.text();
}

// The same for a session: disconnect() with output queued grants one write, drops the rest, and the session closes
// with its socket -- whose destructor must not say the stream ended.
TEST_F(TlsCloseNotify, ASessionThatDropsQueuedOutputSendsNoCloseNotify) {
    RawContext   context{RawContext::role::client};
    RawPeer      peer{context, RawContext::role::client};
    const TlsEnd end = session_ends("cut", peer);
    note("session disconnect() with output queued", end);
    EXPECT_GT(end.received.size(), 0u) << "the case proves nothing: the one write a disconnect() grants wrote nothing";
    EXPECT_LT(end.received.size(), CUT) << "the case proves nothing: everything queued was written";
    EXPECT_FALSE(end.clean()) << "a reply cut short was ended as a whole one: " << end.text();
    EXPECT_EQ(state.destroyed, 1);
}

// A session whose hook clears its queue has nothing left to write: it is handed to the loop as one that wrote
// everything -- and must not be ended as one.
TEST_F(TlsCloseNotify, ASessionWhoseHookClearsItsQueueSendsNoCloseNotify) {
    state.clear_in_hook = true;
    RawContext   context{RawContext::role::client};
    RawPeer      peer{context, RawContext::role::client};
    const TlsEnd end = session_ends("cut", peer);
    note("session disconnect(), its hook clears the queue", end);
    EXPECT_GT(end.received.size(), 0u);
    EXPECT_LT(end.received.size(), CUT) << "the case proves nothing: everything queued was written";
    EXPECT_FALSE(end.clean()) << "a reply cut short was ended as a whole one: " << end.text();
    EXPECT_EQ(state.destroyed, 1);
}

// A session built on `output<>` alone that drops what it had queued: its stream closes with it, and says nothing.
TEST_F(TlsCloseNotify, AnOutputSessionThatDropsQueuedOutputSendsNoCloseNotify) {
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    Registry   registry;
    auto       session = std::make_unique<TlsOutputSession>(registry);
    ASSERT_NO_FATAL_FAILURE(accept_from(peer, session->transport()));
    session->start();
    pump(20ms);
    ASSERT_EQ(session->disconnected_events, 0u) << "the case proves nothing: the session ended before it queued anything";
    session->publish(std::string(CUT, 'c'));
    session->disconnect();
    ASSERT_TRUE(pump_while_not([&] { return registry.released == 1u; })) << "the session was never handed back";
    EXPECT_EQ(session->pendingWrite(), CUT) << "the case proves nothing: nothing was left queued";
    session.reset(); // its owner lets it go: the stream closes the socket
    const TlsEnd end = peer.read_to_end();
    note("output<> session disconnect() with output queued", end);
    EXPECT_FALSE(end.clean()) << "a stream cut short was ended as a whole one: " << end.text();
}

TEST_F(TlsCloseNotify, AnOutputSessionWhoseHookClearsItsQueueSendsNoCloseNotify) {
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    Registry   registry;
    auto       session = std::make_unique<TlsOutputSession>(registry);
    ASSERT_NO_FATAL_FAILURE(accept_from(peer, session->transport()));
    session->clear_in_hook = true;
    session->start();
    pump(20ms);
    ASSERT_EQ(session->disconnected_events, 0u) << "the case proves nothing: the session ended before it queued anything";
    session->publish(std::string(CUT, 'c'));
    session->disconnect();
    ASSERT_TRUE(pump_while_not([&] { return registry.released == 1u; })) << "the session was never handed back";
    EXPECT_EQ(session->pendingWrite(), 0u) << "the case proves nothing: the hook left the queue as it was";
    session.reset();
    const TlsEnd end = peer.read_to_end();
    note("output<> session disconnect(), its hook clears the queue", end);
    EXPECT_FALSE(end.clean()) << "a stream cut short was ended as a whole one: " << end.text();
}

TEST_F(TlsCloseNotify, AnOutputSessionWhoseHookQueuesOutputSendsNoCloseNotify) {
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    Registry   registry;
    auto       session = std::make_unique<TlsOutputSession>(registry);
    ASSERT_NO_FATAL_FAILURE(accept_from(peer, session->transport()));
    session->queue_in_hook = true;
    session->start();
    pump(20ms);
    ASSERT_EQ(session->disconnected_events, 0u);
    session->disconnect();
    ASSERT_TRUE(pump_while_not([&] { return registry.released == 1u; })) << "the session was never handed back";
    EXPECT_EQ(session->pendingWrite(), LAST.size()) << "the case proves nothing: the hook queued nothing";
    session.reset();
    const TlsEnd end = peer.read_to_end();
    note("output<> session disconnect(), its hook queues output", end);
    EXPECT_FALSE(end.clean()) << "a stream cut short was ended as a whole one: " << end.text();
}

TEST_F(TlsCloseNotify, AnOutputSessionWhoseHookClosesItsTransportWithOutputQueuedSendsNoCloseNotify) {
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    Registry   registry;
    auto       session = std::make_unique<TlsOutputSession>(registry);
    ASSERT_NO_FATAL_FAILURE(accept_from(peer, session->transport()));
    session->close_in_hook = true;
    session->start();
    pump(20ms);
    ASSERT_EQ(session->disconnected_events, 0u) << "the case proves nothing: the session ended before it queued anything";
    session->publish(std::string(CUT, 'c'));
    session->disconnect();
    ASSERT_TRUE(pump_while_not([&] { return registry.released == 1u; })) << "the session was never handed back";
    EXPECT_EQ(session->pendingWrite(), CUT) << "the case proves nothing: nothing was left queued";
    session.reset();
    const TlsEnd end = peer.read_to_end();
    note("output<> session disconnect() with output queued, its hook closes the transport", end);
    EXPECT_FALSE(end.clean()) << "a stream cut short was ended as a whole one: " << end.text();
}

// A session whose hook queues output nobody will write: it is dropped with the session, which says nothing.
TEST_F(TlsCloseNotify, ASessionWhoseHookQueuesOutputSendsNoCloseNotify) {
    state.queue_in_hook = true;
    RawContext   context{RawContext::role::client};
    RawPeer      peer{context, RawContext::role::client};
    const TlsEnd end = session_ends("bye", peer);
    note("session disconnect(), its hook queues output", end);
    EXPECT_EQ(end.received, LAST) << "the case proves nothing: the reply before the close was not delivered";
    EXPECT_FALSE(end.clean()) << "a stream cut short was ended as a whole one: " << end.text();
    EXPECT_EQ(state.destroyed, 1);
}

// ...and so does it when something still holds the session after its server released it and closes the transport
// itself: the stream is judged again after the hook, at the dispose, not left to the session's destructor.
TEST_F(TlsCloseNotify, ASessionHeldPastItsReleaseWhoseHookQueuedOutputSendsNoCloseNotify) {
    state.queue_in_hook = true;
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    ASSERT_NO_FATAL_FAILURE(connect_to_server(peer));
    ASSERT_EQ(server->sessions().size(), 1u);
    auto held = server->sessions().begin()->second; // the session outlives its server's release
    ASSERT_TRUE(peer.write("bye\n"));
    ASSERT_TRUE(pump_while_not([&] { return server->sessions().empty(); })) << "the server never released the session";
    EXPECT_EQ(state.disconnected, 1);
    EXPECT_EQ(state.destroyed, 0) << "the case proves nothing: the session did not outlive its release";
    EXPECT_EQ(held->out().size(), LAST.size()) << "the case proves nothing: the hook queued nothing";
    static_cast<void>(held->transport().disconnect()); // its holder closes it
    const TlsEnd end = peer.read_to_end();
    note("session disconnect(), its hook queues output, held past its release, then disconnect()", end);
    EXPECT_EQ(end.received, LAST) << "the case proves nothing: the reply before the close was not delivered";
    EXPECT_FALSE(end.clean()) << "a stream cut short was ended as a whole one: " << end.text();
    held.reset();
    EXPECT_EQ(state.destroyed, 1);
}

// A fatal TLS error ends the session for OpenSSL, which sends the alert the error calls for: no close_notify follows.
TEST_F(TlsCloseNotify, AConnectionThatEndedOnAFatalTlsErrorSendsNoCloseNotify) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsClient  client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    const std::string garbage(64, '\x7f'); // no TLS record starts so
    ASSERT_EQ(qb::io::socket::send(peer.tcp.native_handle(), garbage.data(), static_cast<int>(garbage.size())),
              static_cast<int>(garbage.size()));
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; })) << "the client did not end on a record it cannot read";
    const TlsEnd end = peer.read_to_end();
    note("fatal TLS error", end);
    EXPECT_FALSE(end.clean()) << "a close_notify followed a fatal error: " << end.text();
    EXPECT_EQ(end.octets_after, 0u) << "something followed the fatal alert on the wire: " << end.text();
}

// Before the handshake completed there is no TLS stream to end: the peer reads handshake records, then the FIN.
TEST_F(TlsCloseNotify, ASocketThatDisconnectsBeforeItsHandshakeSendsNoAlert) {
    qb::io::tcp::ssl::socket client;
    client.set_insecure();
    const int ret = client.n_connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
    ASSERT_TRUE(ret == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno()));
    qb::io::tcp::socket peer; // speaks no TLS: it reads what arrives
    ASSERT_EQ(listener.accept(peer), qb::io::SocketStatus::Done);
    ASSERT_EQ(client.handshake_status(), 0) << "the ClientHello leaves, and the peer answers nothing";
    static_cast<void>(client.disconnect());
    client.close();
    const Read read = read_all(peer, kWithinTheLinger, false);
    EXPECT_EQ(read.end, "EOF");
    ASSERT_GE(read.received.size(), 5u) << "no ClientHello reached the peer";
    // Every TLS record the peer got is a handshake record (22): no alert (21).
    for (std::size_t at = 0; at + 5 <= read.received.size();) {
        const auto type   = static_cast<unsigned char>(read.received[at]);
        const auto length = (static_cast<std::size_t>(static_cast<unsigned char>(read.received[at + 3])) << 8)
                            | static_cast<std::size_t>(static_cast<unsigned char>(read.received[at + 4]));
        EXPECT_EQ(type, 22u) << "a record of type " << static_cast<unsigned>(type) << " at octet " << at;
        at += 5 + length;
    }
}

// Before the handshake completes there is no session to end, quietly or otherwise: a quiet_shutdown() made then --
// what the io layer does for a connection its peer ended, whenever that is -- records nothing, and the connection
// that goes on to shake hands is ended as any other.
TEST_F(TlsCloseNotify, AQuietShutdownBeforeTheHandshakeCompletesChangesNothing) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    client.set_insecure();
    const int ret = client.n_connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
    ASSERT_TRUE(ret == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno()));
    ASSERT_EQ(listener.accept(peer.tcp), qb::io::SocketStatus::Done);
    ASSERT_NO_FATAL_FAILURE(peer.attach());
    ASSERT_EQ(client.handshake_status(), 0) << "the ClientHello leaves: the handshake is under way";
    end_quietly(client);
    EXPECT_EQ(SSL_get_shutdown(client.ssl_handle()), 0) << "a session that does not exist yet was recorded as ended";
    const auto deadline = steady::now() + kWithinTheLinger;
    for (;;) {
        const int ours   = client.handshake_status();
        const int theirs = peer.handshake_step();
        ASSERT_GE(ours, 0);
        ASSERT_GE(theirs, 0);
        if (ours == 1 && theirs == 1)
            break;
        ASSERT_LT(steady::now(), deadline) << "the handshake did not complete";
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    static_cast<void>(client.disconnect());
    const TlsEnd end = peer.read_to_end();
    note("quiet_shutdown() mid-handshake, then disconnect()", end);
    EXPECT_CLEAN_END(end, "");
    client.close();
}

// quiet_shutdown(): the socket's owner says the stream is not to be ended -- disconnect() then sends nothing.
TEST_F(TlsCloseNotify, ASocketEndedQuietlySendsNoCloseNotify) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    end_quietly(client);
    EXPECT_NE(SSL_get_shutdown(client.ssl_handle()) & SSL_SENT_SHUTDOWN, 0) << "OpenSSL was not told the session ended";
    EXPECT_FALSE(send_close_notify(client)) << "a close_notify after quiet_shutdown()";
    static_cast<void>(client.disconnect());
    const TlsEnd end = peer.read_to_end();
    note("quiet_shutdown(), disconnect()", end);
    EXPECT_FALSE(end.clean()) << end.text();
    EXPECT_TRUE(end.unexpected_eof()) << end.text();
    client.close();
}

// The socket alone: its peer's close_notify was read, and close_notify() answers it -- true: the alert was written.
TEST_F(TlsCloseNotify, ASocketWhosePeerEndedTheSessionAnswersWithItsOwn) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    ASSERT_EQ(peer.close_notify(), 0);
    ASSERT_EQ(::shutdown(peer.tcp.native_handle(), QB_SD_SEND), 0);
    char       octet    = 0;
    int        got      = 0;
    const auto deadline = steady::now() + kWithinTheLinger;
    while ((got = client.read(&octet, 1)) == 0 && steady::now() < deadline)
        std::this_thread::sleep_for(1ms);
    ASSERT_EQ(got, -1) << "the client never read its peer's close_notify";
    EXPECT_TRUE(send_close_notify(client)) << "the answer to the peer's close_notify was not reported as written";
    EXPECT_FALSE(send_close_notify(client)) << "the answer was sent twice";
    static_cast<void>(client.disconnect());
    const TlsEnd end = peer.read_to_end();
    note("ssl::socket: peer-ended, close_notify(), disconnect()", end);
    EXPECT_CLEAN_END(end, "");
    client.close();
}

// ...and disconnect() alone answers it too.
TEST_F(TlsCloseNotify, ASocketWhosePeerEndedTheSessionAnswersFromDisconnect) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    ASSERT_EQ(peer.close_notify(), 0);
    ASSERT_EQ(::shutdown(peer.tcp.native_handle(), QB_SD_SEND), 0);
    char       octet    = 0;
    int        got      = 0;
    const auto deadline = steady::now() + kWithinTheLinger;
    while ((got = client.read(&octet, 1)) == 0 && steady::now() < deadline)
        std::this_thread::sleep_for(1ms);
    ASSERT_EQ(got, -1) << "the client never read its peer's close_notify";
    static_cast<void>(client.disconnect());
    const TlsEnd end = peer.read_to_end();
    note("ssl::socket: peer-ended, disconnect()", end);
    EXPECT_CLEAN_END(end, "");
    client.close();
}

// An SSL object that writes a descriptor this socket does not own -- a number it closed, or gave away, may name
// another connection by now -- is not asked for the alert.
TEST_F(TlsCloseNotify, AnSslObjectThatWritesAnotherDescriptorIsNotGivenTheAlert) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    Pair                bystander; // an unrelated plain connection
    qb::io::tcp::socket unrelated;
    ASSERT_NO_FATAL_FAILURE(listen_on(bystander));
    ASSERT_EQ(unrelated.connect_v4("127.0.0.1", bystander.port), qb::io::SocketStatus::Done);
    ASSERT_EQ(bystander.listener.accept(bystander.peer), qb::io::SocketStatus::Done);
    ASSERT_EQ(SSL_set_fd(client.ssl_handle(), static_cast<int>(unrelated.native_handle())), 1);
    EXPECT_FALSE(send_close_notify(client)) << "the alert was written to a descriptor the socket does not own";
    static_cast<void>(client.disconnect());
    EXPECT_EQ(read_all(bystander.peer, 200ms, false).received.size(), 0u) << "a TLS record was written into an unrelated connection";
    SSL_set_bio(client.ssl_handle(), nullptr, nullptr);
    client.close();
}

// ─────────────────────────────── one alert, never in the way ───────────────────────────────

TEST_F(TlsCloseNotify, CloseNotifyIsSentOnce) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    ERR_clear_error();
    EXPECT_TRUE(send_close_notify(client)) << "the alert was not written on an idle connection";
    EXPECT_FALSE(send_close_notify(client)) << "a second close_notify";
    static_cast<void>(client.disconnect()); // ...and none from the close either
    EXPECT_EQ(ERR_peek_error(), 0u) << "the close left an entry in the thread's OpenSSL error queue";
    const TlsEnd end = peer.read_to_end();
    note("close_notify() twice, disconnect()", end);
    EXPECT_CLEAN_END(end, "");
    client.close();
}

// The alert closes this side's sending direction alone: what the peer still sends is read as before, and a second
// call neither sends nor reads -- OpenSSL's second SSL_shutdown() would read for the peer's alert and discard the
// application data it met.
TEST_F(TlsCloseNotify, WhatThePeerStillSendsCanBeReadAfterCloseNotify) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    EXPECT_TRUE(send_close_notify(client));
    ASSERT_TRUE(peer.write("y"));
    // In the client's socket before the second call, waited for: a call that read would find it there, and discard it.
    ASSERT_TRUE(wait_for_input(client.native_handle())) << "the case proves nothing: the peer's octet never arrived";
    EXPECT_FALSE(send_close_notify(client));
    char       octet    = 0;
    int        got      = 0;
    const auto deadline = steady::now() + kWithinTheLinger;
    while ((got = client.read(&octet, 1)) == 0 && steady::now() < deadline)
        std::this_thread::sleep_for(1ms);
    EXPECT_EQ(got, 1) << "the peer's octet was lost to a second close_notify()";
    EXPECT_EQ(octet, 'y');
    static_cast<void>(client.disconnect());
    client.close();
}

// A write the socket refuses outright -- its peer reset the connection, and this side has not read that -- fails
// inside OpenSSL, which records it: the close leaves the thread's error queue as it found it.
TEST_F(TlsCloseNotify, AnAlertTheSocketRefusesLeavesNoErrorBehind) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    ASSERT_NO_FATAL_FAILURE(reset_connection(peer.tcp));
    // The reset has arrived once the socket refuses a write (the octet is noise: nobody reads this connection again).
    bool       refused  = false;
    const auto deadline = steady::now() + kWithinTheLinger;
    while (!refused && steady::now() < deadline) {
        refused = qb::io::socket::send(client.native_handle(), "a", 1) < 0 && !qb::io::socket::not_send_error(qb::io::socket::get_last_errno());
        if (!refused)
            std::this_thread::sleep_for(5ms);
    }
    ASSERT_TRUE(refused) << "the case proves nothing: the socket still takes a write after its peer reset the connection";
    ERR_clear_error();
    EXPECT_FALSE(send_close_notify(client)) << "an alert was written into a connection its peer reset";
    EXPECT_EQ(ERR_peek_error(), 0u) << "the refused alert left an entry in the thread's OpenSSL error queue";
    static_cast<void>(client.disconnect());
    client.close();
}

// close_notify() alone leaves the socket's blocking mode to its caller, who may go on reading what the peer still
// sends; disconnect() is the call that makes the socket non-blocking, because it closes the connection.
TEST_F(TlsCloseNotify, CloseNotifyLeavesABlockingSocketBlocking) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    ASSERT_EQ(client.set_nonblocking(false), 0);
    ASSERT_EQ(client.test_nonblocking(), 0);
    EXPECT_TRUE(send_close_notify(client));
    EXPECT_EQ(client.test_nonblocking(), 0) << "close_notify() changed the socket's blocking mode";
    static_cast<void>(client.disconnect());
    const TlsEnd end = peer.read_to_end();
    EXPECT_CLEAN_END(end, "");
    client.close();
}

// A socket filled to the octet: the close goes on at once, with the alert only if the socket took it, and leaves no
// error behind. Where a filled socket stays full (kAFilledSocketStaysFull: Linux, Windows) it takes nothing and the
// close goes on without the alert; on macOS the kernel may have made room by then, and the answer must say which it was.
// "At once" is what the socket is asked: one write that cannot wait, no second one, and no read of the peer's answer.
TEST_F(TlsCloseNotify, AFilledSocketIsClosedAtOnceWithTheAlertOnlyIfItTookIt) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_GT(fill(client.native_handle()), 0u);
    ASSERT_NO_FATAL_FAILURE(inject_once::watch(client));
    const auto written = BIO_number_written(SSL_get_wbio(client.ssl_handle()));
    ERR_clear_error();
    const bool sent = send_close_notify(client);
    const auto took = BIO_number_written(SSL_get_wbio(client.ssl_handle())) - written;
    EXPECT_EQ(sent, took != 0) << "close_notify() answered " << sent << " where the socket took " << took << " octets";
    if (kAFilledSocketStaysFull) {
        EXPECT_FALSE(sent) << "an alert was written into a socket that takes nothing";
    }
    EXPECT_EQ(ERR_peek_error(), 0u) << "the alert left an entry in the thread's OpenSSL error queue";
    EXPECT_EQ(client.disconnect(), 0);
    EXPECT_EQ(inject_once::seen, (inject_once::attempts{.writes = 1})) << "the close waited for a socket that takes nothing";
    client.close();
}

// ...and, on every system, a socket that takes nothing at the moment of the alert: what a socket BIO answers for a full
// send buffer -- "try again later" -- answered to every write. The close goes on without the alert, at once, with no
// error left behind, and the peer reads the end of the connection with no close_notify. So does the close of a socket still
// in blocking mode, whose alert is attempted on a socket that no longer is.
TEST_F(TlsCloseNotify, ASocketThatCannotTakeTheAlertIsClosedWithoutIt) {
    for (const bool blocking : {false, true}) {
        SCOPED_TRACE(blocking ? "disconnect() alone, a blocking socket" : "close_notify(), then disconnect()");
        inject_once::refuse_writes = false; // the handshake writes
        RawContext               context{RawContext::role::server};
        RawPeer                  peer{context, RawContext::role::server};
        qb::io::tcp::ssl::socket client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
        ASSERT_NO_FATAL_FAILURE(settle(peer, client));
        ASSERT_NO_FATAL_FAILURE(inject_once::watch(client));
        ASSERT_EQ(client.set_nonblocking(!blocking), 0);
        inject_once::refuse_writes = true;
        ERR_clear_error();
        if (!blocking) {
            EXPECT_FALSE(send_close_notify(client)) << "an alert was reported written into a socket that takes nothing";
            EXPECT_EQ(inject_once::seen, (inject_once::attempts{.writes = 1}));
        }
        EXPECT_EQ(client.disconnect(), 0);
        EXPECT_EQ(inject_once::seen, (inject_once::attempts{.writes = 1})) << "the close waited for a socket that takes nothing";
        EXPECT_EQ(ERR_peek_error(), 0u) << "the alert that was not written left an entry in the thread's OpenSSL error queue";
        const TlsEnd end = peer.read_to_end();
        note("a socket that takes nothing, closed", end);
        EXPECT_TRUE(end.unexpected_eof()) << "the peer read an alert the socket never took: " << end.text();
        client.close();
    }
}

// A record OpenSSL could not write whole is still its to finish: the alert may not overtake it, and since nothing
// will finish it the stream is cut -- the peer reads no clean end.
TEST_F(TlsCloseNotify, ASocketWithARecordItCouldNotWriteSendsNoAlert) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    const std::string chunk(std::size_t{64} << 10, 'p');
    std::size_t       written = 0;
    for (int ret = 0; (ret = client.write(chunk.data(), chunk.size())) > 0;)
        written += static_cast<std::size_t>(ret);
    ASSERT_GT(written, 0u);
    ERR_clear_error();
    EXPECT_FALSE(send_close_notify(client)) << "an alert overtook a record that was not written whole";
    EXPECT_EQ(ERR_peek_error(), 0u) << "the alert that was not written left an entry in the thread's OpenSSL error queue";
    static_cast<void>(client.disconnect());
    const TlsEnd end = peer.read_to_end();
    note("a record pending, disconnect()", end);
    EXPECT_GE(end.received.size(), written) << "the peer did not read what TLS had taken whole";
    EXPECT_FALSE(end.clean()) << "a stream cut inside a record was ended as a whole one: " << end.text();
    client.close();
}

// The same on a BLOCKING socket, where a write waits for room: the close must not. It makes the socket non-blocking first,
// and asks it for one write; one made on a socket still blocking is counted, not made (`refuse_waits`).
TEST_F(TlsCloseNotify, ABlockingSocketThatCannotTakeTheAlertIsNotWaitedFor) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_GT(fill(client.native_handle()), 0u);
    ASSERT_EQ(client.set_nonblocking(false), 0);
    ASSERT_NO_FATAL_FAILURE(inject_once::watch(client));
    inject_once::refuse_waits = true;
    EXPECT_EQ(client.disconnect(), 0);
    EXPECT_EQ(inject_once::seen, (inject_once::attempts{.writes = 1}));
    EXPECT_EQ(client.test_nonblocking(), 1) << "disconnect() attempted the alert on a blocking socket";
    client.close();
}

// An io object that was never started still has the blocking socket its connect left it: its close hands the descriptor to
// the loop all the same, and must not wait for the alert either.
TEST_F(TlsCloseNotify, AnObjectNeverStartedIsNotWaitedForEither) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsClient  client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    ASSERT_GT(fill(client.transport().native_handle()), 0u);
    ASSERT_EQ(client.transport().set_nonblocking(false), 0);
    ASSERT_NO_FATAL_FAILURE(inject_once::watch(client.transport()));
    inject_once::refuse_waits = true;
    client.drop_now();
    EXPECT_EQ(inject_once::seen, (inject_once::attempts{.writes = 1}));
    EXPECT_EQ(client.disconnected_events, 1u);
    EXPECT_FALSE(client.transport().is_open());
}

// Where the system refuses to make the socket non-blocking, nothing is written: the end of the session is recorded, as a
// quiet one's is, and the peer reads the end of the connection with no close_notify.
TEST_F(TlsCloseNotify, ASocketTheSystemKeepsBlockingIsClosedWithNothingWritten) {
    const struct {
        const char *what;
        bool        object;
    } closes[] = {{"disconnect() alone", false}, {"the close of an object never started", true}};
    for (auto const &close : closes) {
        SCOPED_TRACE(close.what);
        inject_once::watched = false;
        RawContext context{RawContext::role::server};
        RawPeer    peer{context, RawContext::role::server};
        TlsClient  client;
        auto      &socket = client.transport();
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, socket));
        ASSERT_NO_FATAL_FAILURE(settle(peer, socket));
        ASSERT_EQ(socket.set_nonblocking(false), 0);
        ASSERT_NO_FATAL_FAILURE(inject_once::watch(socket));
        inject_once::refuse_waits = true;
        ERR_clear_error();
        // The session object lives past the close: what is recorded in it is read there.
        SSL *const ssl = socket.ssl_handle();
        ASSERT_EQ(SSL_up_ref(ssl), 1);
        const std::unique_ptr<SSL, decltype(&SSL_free)> held{ssl, &SSL_free};
        int                                             asked = 0;
        {
            const qb::io::test::modes_kept kept;
            if (close.object)
                client.drop_now();
            else
                EXPECT_EQ(socket.disconnect(), 0);
            asked = kept.asked;
        }
        EXPECT_GT(asked, 0) << "the mode was not asked for: the case proves nothing";
        EXPECT_EQ(inject_once::seen, inject_once::attempts{});
        EXPECT_NE(SSL_get_shutdown(ssl) & SSL_SENT_SHUTDOWN, 0) << "the end of the session was not recorded";
        EXPECT_EQ(ERR_peek_error(), 0u);
        EXPECT_EQ(client.disconnected_events, close.object ? 1u : 0u);
        socket.close();
        const TlsEnd end = peer.read_to_end();
        note("a socket the system keeps blocking, closed", end);
        EXPECT_TRUE(end.unexpected_eof()) << "the peer read an alert: " << end.text();
    }
}

// ...and an object started on such a socket neither reads nor writes it, whatever it publishes: its end tells the error of
// the refusal.
TEST_F(TlsCloseNotify, AnObjectStartedOnASocketTheSystemKeepsBlockingEndsWithTheRefusal) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsClient  client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client.transport()));
    ASSERT_EQ(client.transport().set_nonblocking(false), 0);
    ASSERT_TRUE(peer.write("a line\n"));
    ASSERT_NO_FATAL_FAILURE(inject_once::watch(client.transport()));
    inject_once::refuse_waits = true;
    {
        const qb::io::test::modes_kept kept;
        client.publish(std::string("before"));
        client.start();
        client.publish(std::string("after"));
        EXPECT_EQ(client.disconnected_events, 0u) << "told from start() itself";
        pump(20ms);
        EXPECT_GT(kept.asked, 0) << "the mode was not asked for: the case proves nothing";
    }
    EXPECT_EQ(inject_once::seen, inject_once::attempts{});
    EXPECT_EQ(client.disconnected_events, 1u);
    EXPECT_EQ(client.reason, 0);
    EXPECT_EQ(client.system_error, qb::io::test::modes_kept::refusal);
    EXPECT_FALSE(client.transport().is_open());
}

// ─────────────────────────────── a stream closed or destroyed with output queued ───────────────────────────────
// Nothing disposed these: no dispose() judged the stream. The stream itself knows what it drops.

TEST_F(TlsCloseNotify, AClientDestroyedWithOutputQueuedSendsNoCloseNotify) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    {
        TlsClient client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
        client.start();
        pump(20ms);
        ASSERT_EQ(client.disconnected_events, 0u);
        client.publish(std::string(LAST));
        ASSERT_EQ(client.queued(), LAST.size()) << "the case proves nothing: nothing is queued";
    } // destroyed while connected: no loop pass wrote what it queued
    const TlsEnd end = peer.read_to_end();
    note("client destroyed with output queued", end);
    EXPECT_TRUE(end.received.empty()) << "the case proves nothing: what was queued was written";
    EXPECT_FALSE(end.clean()) << "a stream cut short was ended as a whole one: " << end.text();
}

TEST_F(TlsCloseNotify, AServerDestroyedWithASessionThatHasOutputQueuedSendsNoCloseNotify) {
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    ASSERT_NO_FATAL_FAILURE(connect_to_server(peer));
    ASSERT_TRUE(peer.write("hold\n"));
    ASSERT_TRUE(pump_while_not([&] { return state.held != 0; })) << "the session never queued its reply";
    server.reset(); // its sessions go with it, undisposed, most of the reply still queued
    const TlsEnd end = peer.read_to_end();
    note("server destroyed, a session with output queued", end);
    EXPECT_LT(end.received.size(), CUT) << "the case proves nothing: everything queued was written";
    EXPECT_FALSE(end.clean()) << "a reply cut short was ended as a whole one: " << end.text();
    EXPECT_EQ(state.destroyed, 1);
}

TEST_F(TlsCloseNotify, ATlsStreamClosedWithOutputQueuedSendsNoCloseNotify) {
    RawContext              context{RawContext::role::server};
    RawPeer                 peer{context, RawContext::role::server};
    qb::io::transport::stcp stream;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, stream.transport()));
    ASSERT_NO_FATAL_FAILURE(settle(peer, stream.transport()));
    ASSERT_NE(stream.publish(LAST.data(), LAST.size()), nullptr);
    stream.close();
    const TlsEnd end = peer.read_to_end();
    note("stcp close() with output queued", end);
    EXPECT_FALSE(end.clean()) << "a stream cut short was ended as a whole one: " << end.text();
}

// ...and with nothing queued it is a whole stream's end, by close() as by the destructor.
TEST_F(TlsCloseNotify, ATlsStreamClosedWithNothingQueuedSendsCloseNotify) {
    RawContext              context{RawContext::role::server};
    RawPeer                 peer{context, RawContext::role::server};
    qb::io::transport::stcp stream;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, stream.transport()));
    ASSERT_NO_FATAL_FAILURE(settle(peer, stream.transport()));
    ASSERT_NE(stream.publish(LAST.data(), LAST.size()), nullptr);
    ASSERT_EQ(stream.write(), static_cast<int>(LAST.size()));
    stream.close();
    const TlsEnd end = peer.read_to_end();
    note("stcp close(), everything written", end);
    EXPECT_CLEAN_END(end, LAST);
}

TEST_F(TlsCloseNotify, ATlsStreamDestroyedWithOutputQueuedSendsNoCloseNotify) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    {
        qb::io::transport::stcp stream;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, stream.transport()));
        ASSERT_NO_FATAL_FAILURE(settle(peer, stream.transport()));
        ASSERT_NE(stream.publish(LAST.data(), LAST.size()), nullptr);
    }
    const TlsEnd end = peer.read_to_end();
    note("stcp destroyed with output queued", end);
    EXPECT_FALSE(end.clean()) << "a stream cut short was ended as a whole one: " << end.text();
}

TEST_F(TlsCloseNotify, AnOutputStreamClosedWithOutputQueuedSendsNoCloseNotify) {
    RawContext                                context{RawContext::role::server};
    RawPeer                                   peer{context, RawContext::role::server};
    qb::io::ostream<qb::io::tcp::ssl::socket> stream;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, stream.transport()));
    ASSERT_NO_FATAL_FAILURE(settle(peer, stream.transport()));
    ASSERT_NE(stream.publish(LAST.data(), LAST.size()), nullptr);
    stream.close();
    const TlsEnd end = peer.read_to_end();
    note("ostream<ssl::socket> close() with output queued", end);
    EXPECT_FALSE(end.clean()) << "a stream cut short was ended as a whole one: " << end.text();
}

// ...and with everything written it is a whole stream's end.
TEST_F(TlsCloseNotify, AnOutputStreamClosedWithNothingQueuedSendsCloseNotify) {
    RawContext                                context{RawContext::role::server};
    RawPeer                                   peer{context, RawContext::role::server};
    qb::io::ostream<qb::io::tcp::ssl::socket> stream;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, stream.transport()));
    ASSERT_NO_FATAL_FAILURE(settle(peer, stream.transport()));
    ASSERT_NE(stream.publish(LAST.data(), LAST.size()), nullptr);
    ASSERT_EQ(stream.write(), static_cast<int>(LAST.size()));
    stream.close();
    const TlsEnd end = peer.read_to_end();
    note("ostream<ssl::socket> close(), everything written", end);
    EXPECT_CLEAN_END(end, LAST);
}

// ─────────────────────────────── sessions stay resumable ───────────────────────────────

// The alert sent, the peer's not awaited, the SSL object freed: the session resumes. Before, freeing the SSL object
// of a connection whose shutdown state was never set made OpenSSL discard its session.
TEST_F(TlsCloseNotify, ASessionResumesAfterAConnectionThisSideClosed) {
    RawContext           context{RawContext::role::server};
    qb::io::ssl::Session session{};
    {
        RawPeer                  peer{context, RawContext::role::server};
        qb::io::tcp::ssl::socket client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
        ASSERT_NO_FATAL_FAILURE(first_connection(peer, client, session));
        static_cast<void>(client.disconnect());
        client.close();
    } // the SSL object is freed here
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    client.resume(session);
    qb::io::ssl::free_session(session);
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    EXPECT_EQ(SSL_session_reused(client.ssl_handle()), 1) << "the client made a full handshake: its saved session was discarded";
    EXPECT_EQ(SSL_session_reused(peer.ssl), 1) << "the server made a full handshake";
    static_cast<void>(client.disconnect());
    client.close();
}

TEST_F(TlsCloseNotify, ASessionResumesOverTls12AfterAConnectionThisSideClosed) {
    RawContext           context{RawContext::role::server, TLS1_2_VERSION};
    qb::io::ssl::Session session{};
    {
        RawPeer                  peer{context, RawContext::role::server};
        qb::io::tcp::ssl::socket client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
        ASSERT_NO_FATAL_FAILURE(first_connection(peer, client, session));
        static_cast<void>(client.disconnect());
        client.close();
    }
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    client.resume(session);
    qb::io::ssl::free_session(session);
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    EXPECT_EQ(SSL_session_reused(client.ssl_handle()), 1) << "the client made a full handshake: its saved session was discarded";
    EXPECT_EQ(SSL_session_reused(peer.ssl), 1) << "the server made a full handshake";
    static_cast<void>(client.disconnect());
    client.close();
}

// The same through the io object, both ways a connection ends: the client's own disconnect(), and the server's
// close_notify -- after which this side says nothing, and its session must stay usable all the same.
TEST_F(TlsCloseNotify, ASessionResumesAfterAnIoObjectEndedItsConnection) {
    RawContext           context{RawContext::role::server};
    qb::io::ssl::Session session{};
    {
        RawPeer   peer{context, RawContext::role::server};
        TlsClient client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
        ASSERT_NO_FATAL_FAILURE(first_connection(peer, client.transport(), session));
        client.start();
        client.disconnect();
        ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
    }
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    client.resume(session);
    qb::io::ssl::free_session(session);
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    EXPECT_EQ(SSL_session_reused(client.ssl_handle()), 1) << "the client made a full handshake: its saved session was discarded";
    static_cast<void>(client.disconnect());
    client.close();
}

TEST_F(TlsCloseNotify, ASessionResumesAfterThePeerEndedTheConnection) {
    RawContext           context{RawContext::role::server};
    qb::io::ssl::Session session{};
    {
        RawPeer   peer{context, RawContext::role::server};
        TlsClient client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
        ASSERT_NO_FATAL_FAILURE(first_connection(peer, client.transport(), session));
        client.start();
        ASSERT_EQ(peer.close_notify(), 0);
        peer.tcp.close();
        ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
        EXPECT_EQ(client.reason, 0);
    }
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    client.resume(session);
    qb::io::ssl::free_session(session);
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    EXPECT_EQ(SSL_session_reused(client.ssl_handle()), 1) << "the client made a full handshake: its saved session was discarded";
    static_cast<void>(client.disconnect());
    client.close();
}

TEST_F(TlsCloseNotify, ASessionResumesOverTls12AfterThePeerEndedTheConnection) {
    RawContext           context{RawContext::role::server, TLS1_2_VERSION};
    qb::io::ssl::Session session{};
    {
        RawPeer   peer{context, RawContext::role::server};
        TlsClient client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
        ASSERT_NO_FATAL_FAILURE(first_connection(peer, client.transport(), session));
        client.start();
        ASSERT_EQ(peer.close_notify(), 0);
        peer.tcp.close();
        ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
        EXPECT_EQ(client.reason, 0);
    }
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    client.resume(session);
    qb::io::ssl::free_session(session);
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    EXPECT_EQ(SSL_session_reused(client.ssl_handle()), 1) << "the client made a full handshake: its saved session was discarded";
    static_cast<void>(client.disconnect());
    client.close();
}

// A reset is a socket error, not a TLS one: a session saved from that connection resumes, as after any other close.
// OpenSSL 3 keeps the session, and this side's end is recorded when the reset is read (no alert follows it); OpenSSL 4
// ends the session there itself, and does not discard the session of an SSL object it left in its error state.
TEST_F(TlsCloseNotify, ASessionResumesAfterThePeerResetTheConnection) {
    for (const int version : {0, TLS1_2_VERSION}) {
        RawContext           context{RawContext::role::server, version};
        qb::io::ssl::Session session{};
        {
            RawPeer   peer{context, RawContext::role::server};
            TlsClient client;
            ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
            ASSERT_NO_FATAL_FAILURE(first_connection(peer, client.transport(), session));
            client.start();
            ASSERT_NO_FATAL_FAILURE(reset_connection(peer.tcp));
            ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
            EXPECT_NE(client.system_error, 0) << "the case proves nothing: the client read no reset";
        }
        RawPeer                  peer{context, RawContext::role::server};
        qb::io::tcp::ssl::socket client;
        client.resume(session);
        qb::io::ssl::free_session(session);
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
        EXPECT_EQ(SSL_session_reused(client.ssl_handle()), 1) << "the client made a full handshake: its saved session was discarded";
        static_cast<void>(client.disconnect());
        client.close();
    }
}

// A connection ended with output dropped sends no alert, and its session is still usable: OpenSSL is told the session
// is over on every close, the silent ones included.
TEST_F(TlsCloseNotify, ASessionResumesAfterAConnectionCutShort) {
    RawContext           context{RawContext::role::server};
    qb::io::ssl::Session session{};
    {
        RawPeer   peer{context, RawContext::role::server};
        TlsClient client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
        ASSERT_NO_FATAL_FAILURE(first_connection(peer, client.transport(), session));
        client.start();
        pump(20ms);
        client.publish(std::string(CUT, 'c'));
        client.disconnect();
        ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
        const TlsEnd end = peer.read_to_end();
        ASSERT_FALSE(end.clean()) << "the case proves nothing: the connection was not cut short";
    }
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    client.resume(session);
    qb::io::ssl::free_session(session);
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    EXPECT_EQ(SSL_session_reused(client.ssl_handle()), 1) << "the client made a full handshake: its saved session was discarded";
    static_cast<void>(client.disconnect());
    client.close();
}

// A bare socket destroyed while connected -- no disconnect(): nothing ended the session -- still leaves a session
// that resumes: OpenSSL is told before the SSL object is freed. So does one whose handle is replaced.
TEST_F(TlsCloseNotify, ASessionResumesAfterASocketWasDestroyedWhileConnected) {
    expect_resumption_after([](qb::io::tcp::ssl::socket &) {});
}

TEST_F(TlsCloseNotify, ASessionResumesAfterASocketWasGivenAnotherHandle) {
    expect_resumption_after([](qb::io::tcp::ssl::socket &client) { client.init(); });
}

// ...and writes nothing: nothing said the stream was whole. The peer reads the end of the connection, no alert.
TEST_F(TlsCloseNotify, ASocketDestroyedWhileConnectedSendsNoCloseNotify) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    {
        qb::io::tcp::ssl::socket client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
        ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    }
    const TlsEnd end = peer.read_to_end();
    note("ssl::socket destroyed while connected", end);
    EXPECT_FALSE(end.clean()) << "a socket nobody disconnected ended its stream as a whole one: " << end.text();
}

TEST_F(TlsCloseNotify, ASocketGivenAnotherHandleWhileConnectedSendsNoCloseNotify) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    client.init();
    client.close();
    const TlsEnd end = peer.read_to_end();
    note("ssl::socket re-init()ed while connected", end);
    EXPECT_FALSE(end.clean()) << "a socket nobody disconnected ended its stream as a whole one: " << end.text();
}

// A socket object that connects again keeps its SSL object. Whatever the last connection's close left in it -- an
// alert a full socket never took -- the next connection starts with its own handshake, not with that alert: OpenSSL
// clears the object when a handshake starts on it. A guard on that, which no code of qb's provides. The socket that
// takes nothing is the filter that answers every write "try again later" (kAFilledSocketStaysFull: a filled socket
// does not stay full on macOS).
TEST_F(TlsCloseNotify, AReconnectAfterAnAlertThatWasNotWrittenShakesHands) {
    RawContext               context{RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    {
        RawPeer peer{context, RawContext::role::server};
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
        ASSERT_NO_FATAL_FAILURE(inject_once::install(client.ssl_handle(), true));
        inject_once::refuse_writes = true;
        ASSERT_FALSE(send_close_notify(client)) << "the case proves nothing: the socket took the alert";
        static_cast<void>(client.disconnect());
        client.close();
        inject_once::refuse_writes = false;
    }
    RawPeer peer{context, RawContext::role::server};
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client)) << "the reconnection did not shake hands";
    ASSERT_EQ(client.write(LAST.data(), LAST.size()), static_cast<int>(LAST.size()));
    const TlsEnd end = peer.read_to_end(kWithinTheLinger, LAST.size());
    EXPECT_EQ(end.received, LAST);
    static_cast<void>(client.disconnect());
    client.close();
}

// ─────────────────────────────── the loop still closes after the peer ───────────────────────────────

// A peer that answers the alert with its own and closes -- what OpenSSL peers do -- ends the close at once: the loop
// drops the answer as bytes and closes on the EOF, not at linger().
TEST_F(TlsCloseNotify, APeerThatAnswersWithItsOwnCloseNotifyEndsTheCloseAtOnce) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsClient  client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    const auto handle = client.transport().native_handle();
    client.set_linger(20s);
    client.start();
    pump(20ms);
    client.disconnect();
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
    ASSERT_EQ(closing(), 1u) << "the peer is still open: the loop is closing the descriptor after it";
    const TlsEnd end = peer.read_to_end(kWithinTheLinger);
    EXPECT_TRUE(end.clean()) << end.text();
    const auto answered = steady::now();
    static_cast<void>(peer.close_notify());
    peer.tcp.close();
    EXPECT_TRUE(pump_while_not([&] { return closing() == 0u; }, kWithinTheLinger))
        << "the peer's answer and EOF did not end the close (" << ms_since(answered) << " ms of a 20 s bound)";
    EXPECT_FALSE(descriptor_open(handle));
}

// A peer that answers and stays: its close_notify and whatever it sends afterwards are bytes to the loop, dropped;
// only its EOF, an error or the bound end the close.
TEST_F(TlsCloseNotify, WhatThePeerSendsAfterTheAlertIsDroppedAndEndsNothing) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsClient  client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    const auto handle = client.transport().native_handle();
    client.set_linger(20s);
    client.start();
    pump(20ms);
    client.disconnect();
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
    const TlsEnd end = peer.read_to_end(kWithinTheLinger);
    EXPECT_TRUE(end.clean()) << end.text();
    static_cast<void>(peer.close_notify());
    const std::string late(4096, 'n');
    EXPECT_EQ(qb::io::socket::send(peer.tcp.native_handle(), late.data(), static_cast<int>(late.size())), static_cast<int>(late.size()));
    pump(100ms);
    EXPECT_EQ(closing(), 1u) << "what the peer sent ended the close: only its EOF, an error or the bound may";
    EXPECT_TRUE(descriptor_open(handle));
    peer.tcp.close();
    EXPECT_TRUE(pump_while_not([&] { return closing() == 0u; }, kWithinTheLinger));
}

// ─────────────────────────────── qb reading qb ───────────────────────────────

// qb's own reader is what it was: a qb client whose qb server closes after its reply reads the reply, then the end
// of the connection as its peer's -- no error, one event -- and the lingering session ends when the client closes.
TEST_F(TlsCloseNotify, AQbClientReadsAQbServersCloseAsThePeersEnd) {
    ASSERT_NO_FATAL_FAILURE(start_server());
    TlsClient client;
    client.transport().set_insecure();
    const int ret = client.transport().n_connect(qb::io::endpoint{"127.0.0.1", server_port}, "localhost");
    ASSERT_TRUE(ret == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno()));
    ASSERT_TRUE(pump_while_not([&] { return client.transport().handshake_status() != 0; })) << "the handshake did not complete";
    ASSERT_EQ(client.transport().handshake_status(), 1);
    client.start();
    client.publish("line\n");
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
    EXPECT_EQ(client.messages, 1u);
    EXPECT_EQ(client.last, LAST);
    EXPECT_EQ(client.reason, 0) << "the server's close must read as the peer's end of the connection";
    EXPECT_EQ(client.system_error, 0);
    EXPECT_FALSE(client.transport().is_open());
    EXPECT_EQ(closing(), 0u) << "a connection its peer ended is closed outright";
    EXPECT_TRUE(pump_while_not([&] { return state.destroyed == 1; }, kWithinTheLinger)) << "the lingering session outlived its peer's close";
}

// ─────────────────────────────── a TLS failure is told ──────────────────────────────────────────────────

namespace tls_close_notify_test {

/// What a client's end told, for a failure message.
std::string
told(TlsClient const &client) {
    return std::string("told reason ") + std::to_string(client.reason) + ", " + client.code.category().name() + " "
           + std::to_string(client.code.value()) + " \"" + client.message + "\"";
}

/// The reason of an OpenSSL error told in `qb::io::ssl::openssl_category()`: its packed code, widened back.
int
openssl_reason(std::error_code const &code) {
    return ERR_GET_REASON(static_cast<unsigned long>(static_cast<unsigned int>(code.value())));
}

/// How the raw server ends a stream qb's client reads.
enum class PeerEnd {
    close_notify,  ///< its close_notify, then its FIN: the one clean end
    fin,           ///< its FIN alone, no close_notify: the stream cut
    reset,         ///< a reset (a linger of zero): a socket error
    fatal_alert,   ///< a FATAL alert of the session -- its OpenSSL refused a record --, then its FIN
    refused_record ///< octets no key of the session wrote, then its FIN: the client refuses the record
};

const char *
name(PeerEnd how) {
    switch (how) {
        case PeerEnd::close_notify:
            return "close_notify + FIN";
        case PeerEnd::fin:
            return "FIN, no close_notify";
        case PeerEnd::reset:
            return "reset";
        case PeerEnd::fatal_alert:
            return "fatal alert + FIN";
        case PeerEnd::refused_record:
            return "a record the client refuses + FIN";
    }
    return "?";
}

/// The raw server ends the stream `how`; what its own OpenSSL said for a fatal alert is returned.
std::string
end_the_stream(RawPeer &peer, PeerEnd how) {
    std::string note;
    switch (how) {
        case PeerEnd::close_notify:
            EXPECT_GE(peer.close_notify(), 0) << "the peer's close_notify was not sent";
            static_cast<void>(::shutdown(peer.tcp.native_handle(), QB_SD_SEND));
            break;
        case PeerEnd::fin:
            static_cast<void>(::shutdown(peer.tcp.native_handle(), QB_SD_SEND));
            break;
        case PeerEnd::reset: {
            ::linger hard{};
            hard.l_onoff  = 1;
            hard.l_linger = 0;
            static_cast<void>(peer.tcp.set_optval(SOL_SOCKET, SO_LINGER, hard));
            peer.tcp.close(QB_SD_NONE); // no shutdown first: its FIN would come before the reset, and be read
            break;
        }
        case PeerEnd::fatal_alert: {
            // A record no key of this session wrote, read from memory in place of the socket: the peer's OpenSSL refuses
            // it and writes to the socket the FATAL alert the refusal calls for -- a genuine alert of the session, as a
            // TLS server sends when it aborts a connection. No close_notify follows.
            static unsigned char junk[5 + 32];
            std::fill(std::begin(junk), std::end(junk), static_cast<unsigned char>(0xAA));
            junk[0] = 0x17;
            junk[1] = 0x03;
            junk[2] = 0x03;
            junk[3] = 0x00;
            junk[4] = 0x20;
            SSL_set0_rbio(peer.ssl, BIO_new_mem_buf(junk, static_cast<int>(sizeof(junk))));
            char c = 0;
            ERR_clear_error();
            const int           n     = SSL_read(peer.ssl, &c, 1);
            const unsigned long first = ERR_peek_error();
            const char *const   text  = first ? ERR_reason_error_string(first) : nullptr;
            note                      = std::string("the peer's SSL_read ") + std::to_string(n) + ", " + (text ? text : "?");
            static_cast<void>(::shutdown(peer.tcp.native_handle(), QB_SD_SEND));
            break;
        }
        case PeerEnd::refused_record: {
            std::array<char, 5 + 32> record{};
            record.fill(static_cast<char>(0x55));
            record[0] = 0x17; // application data, TLS 1.2 on the wire, 32 octets that decrypt to nothing
            record[1] = 0x03;
            record[2] = 0x03;
            record[3] = 0x00;
            record[4] = 0x20;
            EXPECT_EQ(qb::io::socket::send(peer.tcp.native_handle(), record.data(), static_cast<int>(record.size())),
                      static_cast<int>(record.size()));
            static_cast<void>(::shutdown(peer.tcp.native_handle(), QB_SD_SEND));
            break;
        }
    }
    return note;
}

/// What another library leaves in the thread's OpenSSL queue during the client's verification, before the SSL
/// library's own reason: nothing; a certificate store's lookup error (OpenSSL 3.0.2 with no default store queues
/// OSSL_STORE errors so); a system error, the call's errno set with it, as a store's failed open leaves them.
enum class queued_noise { none, store, system, application };
thread_local queued_noise g_noise = queued_noise::none;
/// The oldest and the newest entry of OpenSSL's queue when the application's callback was entered, 0 for an empty
/// queue: what the call had queued before the callback raised its own -- a store's lookups on a host with no default
/// certificate store (OpenSSL 3.0 queues them so), nothing elsewhere.
thread_local std::pair<unsigned long, unsigned long> g_queued_before_the_callback{0, 0};

/// The client's verification, unchanged (`ok` is OpenSSL's), with `g_noise` queued on the way.
int
verify_with_noise(int ok, X509_STORE_CTX *) {
    if (g_noise == queued_noise::store)
        ERR_raise_data(ERR_LIB_OSSL_STORE, OSSL_STORE_R_UNREGISTERED_SCHEME, "planted: no default store");
    if (g_noise == queued_noise::system) {
        ERR_raise_data(ERR_LIB_SYS, ENOENT, "planted: no default store");
        qb::io::socket::set_last_errno(ENOENT);
    }
    if (g_noise == queued_noise::application) { // the application's own word, and its refusal
        g_queued_before_the_callback = {ERR_peek_error(), ERR_peek_last_error()};
        ERR_raise_data(ERR_LIB_USER, 7, "planted: the application's own refusal");
        return 0;
    }
    return ok;
}

/// A handshake that FAILS -- the client verifies, the raw server's certificate is self-signed --: what the client is
/// told. `planted` is what an earlier call of the thread left before each pass (-1: nothing); `queued`, the handshake
/// driven from the write half too; `noise`, what another library queues during the verification.
void
handshake_that_fails_is_told_what_failed_it(std::uint16_t port, qb::io::tcp::listener &listener, int planted, bool queued,
                                            queued_noise noise = queued_noise::none) {
    SCOPED_TRACE(std::string("planted ") + std::to_string(planted) + (queued ? ", output queued" : ", nothing queued")
                 + (noise == queued_noise::store         ? ", a store's error queued first"
                    : noise == queued_noise::system      ? ", a system error queued first"
                    : noise == queued_noise::application ? ", the application's callback raises its own and refuses"
                                                         : ""));
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsClient  client; // verifies: the secure default
    const int  ret = client.transport().n_connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
    ASSERT_TRUE(ret == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno()));
    g_noise = noise;
    struct quiet {
        ~quiet() {
            g_noise = queued_noise::none;
        }
    } const restore;
    if (noise != queued_noise::none) {
        ASSERT_TRUE(client.transport().set_verify_callback(&verify_with_noise, SSL_VERIFY_PEER)) << "the noise cannot be planted";
    }
    ASSERT_EQ(listener.accept(peer.tcp), qb::io::SocketStatus::Done);
    ASSERT_NO_FATAL_FAILURE(peer.attach());
    ASSERT_GE(client.transport().handshake_status(), 0) << "the first step of the client's handshake failed";
    client.start();
    if (queued)
        client.publish(LAST);
    const auto deadline    = steady::now() + kWithinTheLinger;
    bool       theirs_done = false;
    while (client.disconnected_events == 0u && steady::now() < deadline) {
        if (planted >= 0)
            qb::io::socket::set_last_errno(planted);
        qb::io::async::run(EVRUN_NOWAIT);
        if (!theirs_done)
            theirs_done = peer.handshake_step() != 0;
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_EQ(client.disconnected_events, 1u) << "the client whose handshake failed was never told";
    EXPECT_EQ(client.reason, 0) << told(client);
    EXPECT_EQ(&client.code.category(), &qb::io::ssl::openssl_category()) << told(client);
    EXPECT_EQ(openssl_reason(client.code), SSL_R_CERTIFICATE_VERIFY_FAILED) << told(client);
    EXPECT_EQ(client.message.rfind("certificate verify failed", 0), 0u) << told(client);
    EXPECT_NE(client.message.find("self-signed"), std::string::npos) << "the verification's own reason: " << told(client);
    EXPECT_EQ(client.messages, 0u);
}

} // namespace tls_close_notify_test

// A handshake that FAILS is told what failed it: OpenSSL's error in `qb::io::ssl::openssl_category()`, its reason
// in `message` with the verification's own -- never a clean end, never an earlier call's error. It was told reason 0
// and no error, as by 3.3.0, in these eight shapes.
TEST_F(TlsCloseNotify, AHandshakeThatFailsIsToldWhatFailedItNeverACleanEnd) {
    for (const bool queued : {false, true})
        for (const int planted : {-1, 0, EXDEV, EAGAIN})
            ASSERT_NO_FATAL_FAILURE(handshake_that_fails_is_told_what_failed_it(port, listener, planted, queued));
}

// A failed TLS call is told the error OpenSSL's SSL library raised for it, whatever another library queued during
// that call (Huly QB-1284): OpenSSL 3.0.2 with no default certificate store queues its OSSL_STORE lookups' errors before
// the verification's own, and the client was told the store's error; a system error queued first made
// `SSL_get_error()` answer SSL_ERROR_SYSCALL, and the client was told that system error. A verify callback plants each,
// OpenSSL's verdict unchanged: the client is told the verification's failure and its reason, as with nothing queued.
TEST_F(TlsCloseNotify, AHandshakeThatFailsIsToldTheSslLibrarysErrorWhateverAnotherLibraryQueuedFirst) {
    for (const auto noise : {queued_noise::store, queued_noise::system})
        for (const bool queued : {false, true})
            ASSERT_NO_FATAL_FAILURE(handshake_that_fails_is_told_what_failed_it(port, listener, -1, queued, noise));
}

// A verify callback that raises an entry of its own and refuses: the SSL library's reason for the call is "certificate
// verify failed", whatever the application raised before it -- the application's entry is its own word, which it reads
// back from OpenSSL's queue: the queue is left as the call left it (Huly QB-1284). Driven by hand, the queue read right
// after the failing step. What the call had queued before the callback -- a store's lookups on a host with no default
// certificate store, where OpenSSL 3.0 queues them -- stays before the application's entry; where it had queued
// nothing, that entry is the queue's first.
TEST_F(TlsCloseNotify, AVerifyCallbacksOwnErrorIsLeftToTheApplicationAndTheSslLibrarysReasonIsTold) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client; // verifies: the secure default
    const int                ret = client.n_connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
    ASSERT_TRUE(ret == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno()));
    g_noise                      = queued_noise::application;
    g_queued_before_the_callback = {0, 0};
    struct quiet {
        ~quiet() {
            g_noise = queued_noise::none;
        }
    } const restore;
    ASSERT_TRUE(client.set_verify_callback(&verify_with_noise, SSL_VERIFY_PEER));
    ASSERT_EQ(listener.accept(peer.tcp), qb::io::SocketStatus::Done);
    ASSERT_NO_FATAL_FAILURE(peer.attach());
    ASSERT_EQ(client.set_nonblocking(true), 0);
    int        step     = 0;
    const auto deadline = steady::now() + kWithinTheLinger;
    while ((step = client.handshake_status()) == 0 && steady::now() < deadline) {
        static_cast<void>(peer.handshake_step());
        std::this_thread::sleep_for(1ms);
    }
    const int                  err = qb::io::socket::get_last_errno();
    std::vector<unsigned long> queue;
    for (unsigned long e = ERR_get_error(); e != 0; e = ERR_get_error())
        queue.push_back(e);
    std::string read_back;
    for (const unsigned long e : queue)
        read_back += (read_back.empty() ? "" : " -> ") + std::to_string(ERR_GET_LIB(e)) + "/" + std::to_string(ERR_GET_REASON(e));
    const auto [before_first, before_last] = g_queued_before_the_callback;
    const auto own  = std::find_if(queue.begin(), queue.end(), [](unsigned long e) { return ERR_GET_LIB(e) == ERR_LIB_USER; });
    const auto lead = static_cast<std::size_t>(own - queue.begin());
    std::cout << "[ CALLBACK ] told " << client.tls_failure().value() << " \"" << client.tls_failure_message()
              << "\"; the queue read back (lib/reason): " << read_back << "; " << lead << " queued before the callback's own\n";
    EXPECT_EQ(step, -1);
    EXPECT_EQ(err, qb::io::ssl::failure_marker);
    EXPECT_EQ(&client.tls_failure().category(), &qb::io::ssl::openssl_category());
    EXPECT_EQ(openssl_reason(client.tls_failure()), SSL_R_CERTIFICATE_VERIFY_FAILED) << "the application's own entry was told";
    ASSERT_NE(own, queue.end()) << "the record took OpenSSL's queue: the application cannot read back its own entry: " << read_back;
    EXPECT_EQ(ERR_GET_REASON(*own), 7) << read_back;
    if (before_first == 0) {
        EXPECT_EQ(lead, 0u) << "the queue's first is no longer the application's: " << read_back;
    } else { // what the call had queued before the callback, and nothing else, precedes the application's entry
        ASSERT_GT(lead, 0u) << "what the call queued before the callback is gone from the queue: " << read_back;
        EXPECT_EQ(queue.front(), before_first) << "the queue's first is no longer the call's first: " << read_back;
        EXPECT_EQ(queue[lead - 1], before_last) << "the entry before the application's is no longer the call's last: " << read_back;
    }
}

// "Left as the call left it" held entry by entry: a verify callback raises entries of several libraries -- a
// provider's with a text, a system error with none, the system error with reason 0 OpenSSL 4 queues, the application's
// own with and without a text -- and refuses; the socket records the failure (its reader pops the queue and raises it
// again); the queue read back holds each planted entry whole -- library, reason, file, line, function, text and whether
// the text is a string --, then the SSL library's reason (Huly QB-1284). What the call had queued before the callback
// -- a store's lookups on a host with no default certificate store, where OpenSSL 3.0 queues them -- is read back
// before the planted entries, its oldest and its newest entry whole; where it had queued nothing, the planted entries
// are the queue's first.
namespace tls_close_notify_test {
struct planted_entry {
    unsigned long code;
    std::string   file, func, data;
    int           line, flags;
};
thread_local std::vector<planted_entry> g_planted;
/// The oldest and the newest entry of the queue when the callback was entered, their code 0 for an empty queue.
thread_local std::pair<planted_entry, planted_entry> g_queued_before;

planted_entry
last_raised() {
    const char *file = nullptr, *func = nullptr, *data = nullptr;
    int         line = 0, flags = 0;
    const auto  code = ERR_peek_last_error_all(&file, &line, &func, &data, &flags);
    return {code, file ? file : "", func ? func : "", data ? data : "", line, flags};
}

planted_entry
first_queued() {
    const char *file = nullptr, *func = nullptr, *data = nullptr;
    int         line = 0, flags = 0;
    const auto  code = ERR_peek_error_all(&file, &line, &func, &data, &flags);
    return {code, file ? file : "", func ? func : "", data ? data : "", line, flags};
}

/// Every field of an entry read back against the entry as it was raised.
void
expect_the_same_entry(planted_entry const &got, planted_entry const &want) {
    EXPECT_EQ(got.code, want.code);
    EXPECT_EQ(ERR_GET_LIB(got.code), ERR_GET_LIB(want.code));
    EXPECT_EQ(ERR_GET_REASON(got.code), ERR_GET_REASON(want.code));
    EXPECT_EQ(got.file, want.file);
    EXPECT_EQ(got.line, want.line);
    EXPECT_EQ(got.func, want.func);
    EXPECT_EQ(got.data, want.data);
    EXPECT_EQ(got.flags & ERR_TXT_STRING, want.flags & ERR_TXT_STRING);
}

int
verify_raising_entries(int, X509_STORE_CTX *) {
    g_queued_before = {first_queued(), last_raised()};
    g_planted.clear();
    ERR_raise_data(ERR_LIB_PROV, PROV_R_CIPHER_OPERATION_FAILED, "planted: a provider's entry with a text");
    g_planted.push_back(last_raised());
    ERR_raise(ERR_LIB_SYS, ENOENT);
    g_planted.push_back(last_raised());
    ERR_raise(ERR_LIB_SYS, 0);
    g_planted.push_back(last_raised());
    ERR_raise_data(ERR_LIB_USER, 7, "planted: the application's own, with a text");
    g_planted.push_back(last_raised());
    ERR_raise(ERR_LIB_USER, 8);
    g_planted.push_back(last_raised());
    return 0;
}
} // namespace tls_close_notify_test

TEST_F(TlsCloseNotify, TheQueueATlsFailureReadIsLeftEntryByEntryAsTheCallLeftIt) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    const int                ret = client.n_connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
    ASSERT_TRUE(ret == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno()));
    ASSERT_TRUE(client.set_verify_callback(&verify_raising_entries, SSL_VERIFY_PEER));
    ASSERT_EQ(listener.accept(peer.tcp), qb::io::SocketStatus::Done);
    ASSERT_NO_FATAL_FAILURE(peer.attach());
    ASSERT_EQ(client.set_nonblocking(true), 0);
    int        step     = 0;
    const auto deadline = steady::now() + kWithinTheLinger;
    while ((step = client.handshake_status()) == 0 && steady::now() < deadline) {
        static_cast<void>(peer.handshake_step());
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_EQ(step, -1);
    ASSERT_EQ(g_planted.size(), 5u) << "the callback did not run";
    EXPECT_EQ(openssl_reason(client.tls_failure()), SSL_R_CERTIFICATE_VERIFY_FAILED) << client.tls_failure_message();
    std::vector<planted_entry> back;
    for (;;) {
        const char *file = nullptr, *func = nullptr, *data = nullptr;
        int         line = 0, flags = 0;
        const auto  code = ERR_get_error_all(&file, &line, &func, &data, &flags);
        if (code == 0)
            break;
        back.push_back({code, file ? file : "", func ? func : "", data ? data : "", line, flags});
    }
    // The planted entries are where the first of them is -- found by its code, file and line, the callback's own raise.
    const auto first = std::find_if(back.begin(), back.end(), [](planted_entry const &e) {
        auto const &want = g_planted.front();
        return e.code == want.code && e.file == want.file && e.line == want.line;
    });
    const auto lead  = static_cast<std::size_t>(first - back.begin());
    std::cout << "[  QUEUE   ] " << back.size() << " entries read back, " << (first == back.end() ? std::size_t{0} : lead)
              << " queued before the callback's own" << (g_queued_before.first.code == 0 ? " (the queue was empty when it was entered)" : "")
              << '\n';
    ASSERT_NE(first, back.end()) << "the first planted entry is not in the queue read back, by its code, file and line";
    if (g_queued_before.first.code == 0) {
        EXPECT_EQ(lead, 0u) << "the queue's first is no longer the first planted entry";
    } else { // what the call had queued before the callback, and nothing else, precedes the planted entries
        ASSERT_GT(lead, 0u) << "what the call queued before the callback is gone from the queue";
        {
            SCOPED_TRACE("the oldest entry the call had queued before the callback");
            expect_the_same_entry(back.front(), g_queued_before.first);
        }
        {
            SCOPED_TRACE("the newest entry the call had queued before the callback");
            expect_the_same_entry(back[lead - 1], g_queued_before.second);
        }
    }
    ASSERT_GT(back.size(), lead + g_planted.size()) << "the queue lost entries";
    for (std::size_t i = 0; i < g_planted.size(); ++i) {
        SCOPED_TRACE("planted entry " + std::to_string(i));
        expect_the_same_entry(back[lead + i], g_planted[i]);
    }
    const auto ssl_entry = std::find_if(back.begin() + static_cast<std::ptrdiff_t>(lead + g_planted.size()), back.end(),
                                        [](planted_entry const &e) { return ERR_GET_LIB(e.code) == ERR_LIB_SSL; });
    ASSERT_NE(ssl_entry, back.end()) << "the SSL library's reason is gone from the queue";
    EXPECT_EQ(ERR_GET_REASON(ssl_entry->code), SSL_R_CERTIFICATE_VERIFY_FAILED);
}

// The same, whatever the queue's length: a verify callback raises 15 entries -- the ring's capacity: with OpenSSL's own
// reason after them, its oldest is dropped -- then 20 -- the ring wrapped --, each with a file, a function and a text of
// its own, a text of 600 bytes and one of 1500; the queue read back after the failure is the queue left, entry by entry: the newest of
// the planted ones OpenSSL kept, whole, then the SSL library's reason (Huly QB-1284). Run under the sanitizers too: the
// strings are OpenSSL's own, freed when a slot is taken again, and the reader keeps no copy of them.
namespace tls_close_notify_test {
thread_local int                        g_raise_count = 0;
thread_local std::vector<planted_entry> g_raised;

std::string const &
planted_name(char const *kind, int i) {
    static std::array<std::array<std::string, 20>, 2> names = [] {
        std::array<std::array<std::string, 20>, 2> all;
        for (int k = 0; k < 20; ++k) {
            all[0][static_cast<std::size_t>(k)] = "planted/file-" + std::to_string(k) + ".c";
            all[1][static_cast<std::size_t>(k)] = "planted_function_" + std::to_string(k);
        }
        return all;
    }();
    return names[kind[0] == 'f' && kind[1] == 'i' ? 0 : 1][static_cast<std::size_t>(i)];
}

int
verify_raising_many(int, X509_STORE_CTX *) {
    static const std::string long_text   = "planted: a text of 600 bytes " + std::string(571, 'x');
    static const std::string longer_text = "planted: a text of 1500 bytes " + std::string(1470, 'y');
    g_raised.clear();
    for (int i = 0; i < g_raise_count; ++i) {
        ERR_new();
        ERR_set_debug(planted_name("file", i).c_str(), 100 + i, planted_name("function", i).c_str());
        if (i == 3)
            ERR_set_error(ERR_LIB_USER, 10 + i, "%s", long_text.c_str());
        else if (i == 5) { // past OpenSSL's own bound for a formatted text (ERR_MAX_DATA_SIZE, 1024): appended, as a store's path is
            ERR_set_error(ERR_LIB_USER, 10 + i, nullptr);
            ERR_add_error_data(1, longer_text.c_str());
        } else
            ERR_set_error(ERR_LIB_USER, 10 + i, "planted: entry %d", i);
        g_raised.push_back(last_raised());
    }
    return 0;
}
} // namespace tls_close_notify_test

TEST_F(TlsCloseNotify, TheQueueATlsFailureReadIsLeftAsItWasWhateverItsLength) {
    for (const int count : {15, 20}) {
        SCOPED_TRACE(std::to_string(count) + " entries raised by the callback");
        RawContext               context{RawContext::role::server};
        RawPeer                  peer{context, RawContext::role::server};
        qb::io::tcp::ssl::socket client;
        const int                ret = client.n_connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
        ASSERT_TRUE(ret == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno()));
        g_raise_count = count;
        ASSERT_TRUE(client.set_verify_callback(&verify_raising_many, SSL_VERIFY_PEER));
        ASSERT_EQ(listener.accept(peer.tcp), qb::io::SocketStatus::Done);
        ASSERT_NO_FATAL_FAILURE(peer.attach());
        ASSERT_EQ(client.set_nonblocking(true), 0);
        int        step     = 0;
        const auto deadline = steady::now() + kWithinTheLinger;
        while ((step = client.handshake_status()) == 0 && steady::now() < deadline) {
            static_cast<void>(peer.handshake_step());
            std::this_thread::sleep_for(1ms);
        }
        ASSERT_EQ(step, -1);
        ASSERT_EQ(g_raised.size(), static_cast<std::size_t>(count)) << "the callback did not run";
        EXPECT_EQ(openssl_reason(client.tls_failure()), SSL_R_CERTIFICATE_VERIFY_FAILED) << client.tls_failure_message();
        std::vector<planted_entry> back;
        for (;;) {
            const char *file = nullptr, *func = nullptr, *data = nullptr;
            int         line = 0, flags = 0;
            const auto  code = ERR_get_error_all(&file, &line, &func, &data, &flags);
            if (code == 0)
                break;
            back.push_back({code, file ? file : "", func ? func : "", data ? data : "", line, flags});
        }
        const auto lead = static_cast<std::size_t>(
            std::find_if(back.begin(), back.end(), [](planted_entry const &e) { return ERR_GET_LIB(e.code) != ERR_LIB_USER; }) - back.begin());
        std::cout << "[  QUEUE   ] " << count << " raised: " << back.size() << " read back, " << lead << " of them planted\n";
        ASSERT_GT(lead, 0u) << "no planted entry is left";
        ASSERT_LT(lead, back.size()) << "the SSL library's reason is gone from the queue";
        EXPECT_EQ(ERR_GET_REASON(back[lead].code), SSL_R_CERTIFICATE_VERIFY_FAILED);
        for (std::size_t i = 0; i < lead; ++i) {
            auto const &want = g_raised[g_raised.size() - lead + i];
            auto const &got  = back[i];
            SCOPED_TRACE("planted entry " + std::to_string(g_raised.size() - lead + i));
            EXPECT_EQ(got.code, want.code);
            EXPECT_EQ(got.file, want.file);
            EXPECT_EQ(got.line, want.line);
            EXPECT_EQ(got.func, want.func);
            EXPECT_EQ(got.data.size(), want.data.size());
            EXPECT_EQ(got.data, want.data);
            EXPECT_EQ(got.flags & ERR_TXT_STRING, want.flags & ERR_TXT_STRING);
        }
    }
}

// An entry whose datum is no string -- raised with `ERR_set_error_data(datum, 0)`: octets as far as OpenSSL knows,
// which no reader may take for text -- is put back without it: the reader raises each entry again with its text, and
// such a datum has none (Huly QB-1284). A verify callback raises one and refuses; the entry read back after the failure
// keeps its library and reason, with no datum and no `ERR_TXT_STRING`. Taken for a string, the octets came back as its
// text, for whoever prints the queue to read as one.
namespace tls_close_notify_test {
thread_local bool g_octets_planted = false;

/// Raises an entry of the application's whose datum is no string -- its octets NUL-terminated all the same, so that a
/// reader taking them for a string reads no further than they go --, and refuses the certificate.
int
verify_raising_a_datum_that_is_no_string(int, X509_STORE_CTX *) {
    static char octets[] = "planted: octets, not a string";
    ERR_raise(ERR_LIB_USER, 9);
    ERR_set_error_data(octets, 0);
    g_octets_planted = true;
    return 0;
}
} // namespace tls_close_notify_test

TEST_F(TlsCloseNotify, TheQueueATlsFailureReadPutsADatumThatIsNoStringBackWithoutIt) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    const int                ret = client.n_connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
    ASSERT_TRUE(ret == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno()));
    g_octets_planted = false;
    ASSERT_TRUE(client.set_verify_callback(&verify_raising_a_datum_that_is_no_string, SSL_VERIFY_PEER));
    ASSERT_EQ(listener.accept(peer.tcp), qb::io::SocketStatus::Done);
    ASSERT_NO_FATAL_FAILURE(peer.attach());
    ASSERT_EQ(client.set_nonblocking(true), 0);
    int        step     = 0;
    const auto deadline = steady::now() + kWithinTheLinger;
    while ((step = client.handshake_status()) == 0 && steady::now() < deadline) {
        static_cast<void>(peer.handshake_step());
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_EQ(step, -1);
    ASSERT_TRUE(g_octets_planted) << "the callback did not run";
    EXPECT_EQ(openssl_reason(client.tls_failure()), SSL_R_CERTIFICATE_VERIFY_FAILED) << client.tls_failure_message();
    std::vector<planted_entry> back;
    for (;;) {
        const char *file = nullptr, *func = nullptr, *data = nullptr;
        int         line = 0, flags = 0;
        const auto  code = ERR_get_error_all(&file, &line, &func, &data, &flags);
        if (code == 0)
            break;
        back.push_back({code, file ? file : "", func ? func : "", data ? data : "", line, flags});
    }
    // The planted entry, wherever it stands: a host with no default certificate store queues its lookups before it.
    const auto planted = std::find_if(
        back.begin(), back.end(), [](planted_entry const &e) { return ERR_GET_LIB(e.code) == ERR_LIB_USER && ERR_GET_REASON(e.code) == 9; });
    ASSERT_NE(planted, back.end()) << "the planted entry is not in the queue read back";
    std::cout << "[  QUEUE   ] " << back.size() << " entries read back; the planted one: datum \"" << planted->data << "\", flags "
              << planted->flags << '\n';
    EXPECT_EQ(planted->flags & ERR_TXT_STRING, 0) << "a datum that is no string came back as a string";
    EXPECT_EQ(planted->data, "") << "a datum that is no string came back";
}

// A call of qb::crypto that OpenSSL refuses names the queue's oldest entry and leaves the queue empty (crypto.h,
// detail::openssl_error_drain; Huly QB-1284). A TLS call that failed on the thread leaves its entries in OpenSSL's
// queue for the application to read: a CBC decrypt whose padding is bad, made after it on that thread, is named by the
// TLS failure's first entry, as in 3.3.0 -- which took that one off and left the rest, the decrypt's own with them --,
// and nothing is left in the queue. The socket's own record of the failure, tls_failure(), does not read the queue: it
// says after the decrypt what it said before. An application reads the queue before it calls qb::crypto.
namespace tls_close_notify_test {
/// A client handshake against a raw peer that answers in plain text: the last step's answer, -1 once it failed.
int
a_handshake_answered_in_plain_text(qb::io::tcp::listener &listener, std::uint16_t port, qb::io::tcp::ssl::socket &client) {
    const int ret = client.n_connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
    EXPECT_TRUE(ret == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno()));
    qb::io::tcp::socket peer;
    EXPECT_EQ(listener.accept(peer), qb::io::SocketStatus::Done);
    EXPECT_EQ(client.set_nonblocking(true), 0);
    constexpr char plain[] = "HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n";
    EXPECT_GT(peer.write(plain, sizeof(plain) - 1), 0);
    int        step     = 0;
    const auto deadline = steady::now() + kWithinTheLinger;
    while ((step = client.handshake_status()) == 0 && steady::now() < deadline)
        std::this_thread::sleep_for(1ms);
    return step;
}
} // namespace tls_close_notify_test

TEST_F(TlsCloseNotify, ACryptoFailureAfterAFailedTlsCallOnTheThreadNamesTheOldestEntryAndEmptiesTheQueue) {
    const std::vector<unsigned char> key(32, 0x11), iv(16, 0x22), garbage(32, 0x55); // a CBC final whose padding is bad
    const auto                       said = [&] {
        try {
            static_cast<void>(qb::crypto::decrypt(garbage, key, iv, qb::crypto::SymmetricAlgorithm::AES_256_CBC));
        } catch (std::runtime_error const &e) {
            return std::string(e.what());
        }
        return std::string();
    };
    ERR_clear_error();
    const std::string own = said();
    ASSERT_FALSE(own.empty()) << "the decrypt did not fail: the case proves nothing";
    EXPECT_EQ(ERR_peek_error(), 0ul) << "the refused decrypt left its entry in an empty queue";
    ERR_clear_error();
    qb::io::tcp::ssl::socket client;
    ASSERT_EQ(a_handshake_answered_in_plain_text(listener, port, client), -1);
    ASSERT_TRUE(client.tls_failure()) << "no failure recorded: the case proves nothing";
    const std::error_code told  = client.tls_failure();
    const planted_entry   first = first_queued();
    ASSERT_NE(first.code, 0ul) << "the failed call left nothing in the queue: the case proves nothing";
    char oldest[256];
    ERR_error_string_n(first.code, oldest, sizeof(oldest));
    const std::string after = said();
    std::cout << "[  CRYPTO  ] the TLS call was told \"" << client.tls_failure_message() << "\"; the decrypt then said \"" << after
              << "\"; from an empty queue \"" << own << "\"\n";
    EXPECT_EQ(after, std::string("Failed to finalize decryption: ") + oldest) << "the queue's oldest entry is the one named";
    EXPECT_EQ(ERR_peek_error(), 0ul) << "the refused decrypt left an entry in the queue";
    EXPECT_EQ(client.tls_failure(), told) << "the socket's record of its failure changed with the queue";
    ERR_clear_error();
}

// handshake_complete() speaks of the connection the socket holds: true once its handshake completed, false after a
// close() of the socket -- which left the flag set until the next setup, a socket with no descriptor answering true --
// and after a disconnect() (Huly QB-1284).
TEST_F(TlsCloseNotify, AHandshakeIsCompleteOnlyWhileItsConnectionIsOpen) {
    for (const bool by_close : {true, false}) {
        SCOPED_TRACE(by_close ? "close()" : "disconnect()");
        RawContext               context{RawContext::role::server};
        RawPeer                  peer{context, RawContext::role::server};
        qb::io::tcp::ssl::socket client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
        ASSERT_TRUE(client.handshake_complete()) << "the case proves nothing: no handshake completed";
        if (by_close)
            client.close();
        else
            static_cast<void>(client.disconnect());
        EXPECT_EQ(client.is_open(), !by_close); // disconnect() shuts the connection down and keeps the descriptor
        EXPECT_FALSE(client.handshake_complete()) << "an ended connection answered its handshake complete";
    }
}

// A refused certificate whose alert cannot be written -- the client's sending half shut before the step that refuses
// it, the peer gone for that write: EPIPE --, a store's or a system error queued first or nothing: the SSL library's
// reason, "certificate verify failed", is told -- never the broken pipe, never nothing recorded (Huly QB-1284: a system
// error queued first made SSL_get_error() answer SSL_ERROR_SYSCALL, and the handshake's failure told the thread's EPIPE).
TEST_F(TlsCloseNotify, ARefusedCertificateWhoseAlertCannotBeWrittenIsToldTheVerificationsFailure) {
    for (const auto noise : {queued_noise::none, queued_noise::store, queued_noise::system})
        for (const bool alert_fails : {false, true}) {
            SCOPED_TRACE(std::string(noise == queued_noise::none    ? "nothing queued first"
                                     : noise == queued_noise::store ? "a store's error first"
                                                                    : "a system error first")
                         + (alert_fails ? ", the alert's write fails" : ", the alert is written"));
            RawContext               context{RawContext::role::server};
            RawPeer                  peer{context, RawContext::role::server};
            qb::io::tcp::ssl::socket client;
            const int                ret = client.n_connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
            ASSERT_TRUE(ret == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno()));
            g_noise = noise;
            struct quiet {
                ~quiet() {
                    g_noise = queued_noise::none;
                }
            } const restore;
            ASSERT_TRUE(client.set_verify_callback(&verify_with_noise, SSL_VERIFY_PEER));
            ASSERT_EQ(listener.accept(peer.tcp), qb::io::SocketStatus::Done);
            ASSERT_NO_FATAL_FAILURE(peer.attach());
            ASSERT_EQ(client.set_nonblocking(true), 0);
            ASSERT_EQ(client.handshake_status(), 0) << "the client's first step";
            const auto deadline = steady::now() + kWithinTheLinger; // the server's flight, whole, before the client reads any of it
            while (!input_waiting(client.native_handle()) && steady::now() < deadline) {
                static_cast<void>(peer.handshake_step());
                std::this_thread::sleep_for(1ms);
            }
            ASSERT_TRUE(input_waiting(client.native_handle()));
            std::this_thread::sleep_for(20ms);
            if (alert_fails) {
                ASSERT_EQ(::shutdown(client.native_handle(), QB_SD_SEND), 0);
            }
            int step = 0;
            for (int i = 0; i < 200 && (step = client.handshake_status()) == 0; ++i)
                std::this_thread::sleep_for(1ms);
            const int err = qb::io::socket::get_last_errno();
            EXPECT_EQ(step, -1);
            EXPECT_EQ(err, qb::io::ssl::failure_marker) << "the thread's error " << err << ": " << std::strerror(err);
            EXPECT_EQ(&client.tls_failure().category(), &qb::io::ssl::openssl_category()) << client.tls_failure_message();
            EXPECT_EQ(openssl_reason(client.tls_failure()), SSL_R_CERTIFICATE_VERIFY_FAILED) << client.tls_failure_message();
            ERR_clear_error();
        }
}

// A record-layer fault after the handshake -- a record the peer writes outside TLS -- is told the SSL library's reason
// for it, never the "record layer failure" OpenSSL 3.2 and later raise after every one of them (Huly QB-1284; measured
// on OpenSSL 3.0.2, 3.5.7, 3.5.10, 3.6.3 and 4.1.1): a record no key of the session wrote,
// "decryption failed or bad record mac"; one longer than TLS allows, one octet past its version's bound and written
// whole -- 16641 for TLS 1.3, "encrypted length too long" on every line; 18433 for TLS 1.2, "packet length too long" on
// OpenSSL 3.0 and 3.1 (past their 18432, before the TLS 1.3 bound is read: 3.0.13 tells it for any length past 18432,
// TLS 1.3 too), "encrypted length too long" from 3.2 --; one of another protocol version,
// "wrong version number". A provider's entry queued before the reason on some lines (4.1.1, 3.5 over TLS 1.2) is never
// what is told.
TEST_F(TlsCloseNotify, ARecordLayerFaultIsToldItsReasonNeverOpenSslsWrapper) {
    std::vector<unsigned char> undecryptable(5 + 32, 0x55);
    undecryptable[0] = 0x17, undecryptable[1] = 0x03, undecryptable[2] = 0x03, undecryptable[3] = 0x00, undecryptable[4] = 0x20;
    std::vector<unsigned char> other_version(5 + 32, 0x55);
    other_version[0] = 0x17, other_version[1] = 0x09, other_version[2] = 0x09, other_version[3] = 0x00, other_version[4] = 0x20;
    for (const int version : {0, TLS1_2_VERSION}) {
        const std::size_t          length = version == TLS1_2_VERSION ? 18433 : 16641; // one octet past the version's bound
        std::vector<unsigned char> too_long(5 + length, 0x55);
        too_long[0] = 0x17, too_long[1] = 0x03, too_long[2] = 0x03;
        too_long[3] = static_cast<unsigned char>(length >> 8), too_long[4] = static_cast<unsigned char>(length & 0xFF);
        const int too_long_reason =
            version == TLS1_2_VERSION && OPENSSL_VERSION_NUMBER < 0x30200000L ? SSL_R_PACKET_LENGTH_TOO_LONG : SSL_R_ENCRYPTED_LENGTH_TOO_LONG;
        const struct {
            const char                       *what;
            std::vector<unsigned char> const &octets;
            int                               reason;
        } faults[] = {
            {"a record no key of the session wrote", undecryptable, SSL_R_DECRYPTION_FAILED_OR_BAD_RECORD_MAC},
            {"a record longer than TLS allows", too_long, too_long_reason},
            {"a record of another protocol version", other_version, SSL_R_WRONG_VERSION_NUMBER}
        };
        for (auto const &fault : faults) {
            SCOPED_TRACE(std::string(version ? "TLS 1.2, " : "TLS 1.3, ") + fault.what);
            RawContext               context{RawContext::role::server, version};
            RawPeer                  peer{context, RawContext::role::server};
            qb::io::tcp::ssl::socket client;
            ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
            ASSERT_EQ(qb::io::socket::send(peer.tcp.native_handle(), reinterpret_cast<const char *>(fault.octets.data()),
                                           static_cast<int>(fault.octets.size())),
                      static_cast<int>(fault.octets.size()));
            ASSERT_TRUE(wait_for_input(client.native_handle()));
            char buffer[256];
            int  n = 0;
            for (int i = 0; i < 200 && (n = client.read(buffer, sizeof(buffer))) == 0; ++i)
                std::this_thread::sleep_for(1ms);
            const int err = qb::io::socket::get_last_errno();
            std::cout << "[  RECORD  ] " << (version ? "TLS 1.2, " : "TLS 1.3, ") << fault.what << ": told "
                      << openssl_reason(client.tls_failure()) << " \"" << client.tls_failure_message() << "\"\n";
            EXPECT_EQ(n, -1);
            EXPECT_EQ(err, qb::io::ssl::failure_marker);
            EXPECT_EQ(&client.tls_failure().category(), &qb::io::ssl::openssl_category()) << client.tls_failure_message();
            EXPECT_EQ(openssl_reason(client.tls_failure()), fault.reason) << client.tls_failure_message();
            ERR_clear_error();
        }
    }
}

// How a stream the raw server ends is told to qb's client, each end at the READ that meets it -- where the answer is
// fresh: `SSL_get_error()` says SSL_ERROR_ZERO_RETURN for the peer's close_notify alone, the one clean end; a FIN with
// no close_notify is a truncation, `qb::io::ssl::error::stream_truncated`; a reset its system error; a FATAL alert the
// peer sent, and a record the client refuses, OpenSSL's error in `qb::io::ssl::openssl_category()`, its reason
// in `message` (every `SSL_read()` of 0 was taken for the peer's close_notify, and a
// fatal alert, a refused record and a bare FIN were each told reason 0, no error -- `SSL_RECEIVED_SHUTDOWN` does not
// tell a fatal alert from a close_notify). Over TLS 1.3 and TLS 1.2; `mid_stream`, a message read first.
TEST_F(TlsCloseNotify, APeersCloseNotifyThenItsFinIsTheOneCleanEnd) {
    for (const int version : {0, TLS1_2_VERSION}) {
        SCOPED_TRACE(version ? "TLS 1.2" : "TLS 1.3");
        RawContext context{RawContext::role::server, version};
        RawPeer    peer{context, RawContext::role::server};
        TlsClient  client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
        client.start();
        ASSERT_TRUE(peer.write("hello\n"));
        ASSERT_TRUE(pump_while_not([&] { return client.messages == 1u; }, kWithinTheLinger)) << "the client read nothing";
        end_the_stream(peer, PeerEnd::close_notify);
        ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }, kWithinTheLinger)) << "the client was never told";
        EXPECT_EQ(client.reason, 0) << told(client);
        EXPECT_FALSE(client.code) << told(client);
        EXPECT_TRUE(client.message.empty()) << told(client);
    }
}

// A stream that ends WITHOUT the peer's close_notify -- its TCP FIN alone, mid-stream or before its first octet -- is
// told a truncation: `qb::io::ssl::error::stream_truncated`, OpenSSL's "unexpected eof while reading" in `message`,
// what came before it delivered. It was a clean end. qb-io tells it; a protocol may tolerate it -- curl and nginx do
// (`SSL_OP_IGNORE_UNEXPECTED_EOF`) --, and RFC 9112 section 9.8 makes a close-delimited response complete only after a
// closure alert.
TEST_F(TlsCloseNotify, AStreamCutWithoutThePeersCloseNotifyIsToldATruncation) {
    for (const int version : {0, TLS1_2_VERSION})
        for (const bool mid_stream : {true, false}) {
            SCOPED_TRACE(std::string(version ? "TLS 1.2, " : "TLS 1.3, ") + (mid_stream ? "mid-stream" : "before its first octet"));
            RawContext context{RawContext::role::server, version};
            RawPeer    peer{context, RawContext::role::server};
            TlsClient  client;
            ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
            client.start();
            if (mid_stream) {
                ASSERT_TRUE(peer.write("hello\n"));
                ASSERT_TRUE(pump_while_not([&] { return client.messages == 1u; }, kWithinTheLinger)) << "the client read nothing";
            }
            end_the_stream(peer, PeerEnd::fin);
            ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }, kWithinTheLinger)) << "the client was never told";
            EXPECT_EQ(client.reason, 0) << told(client);
            EXPECT_EQ(client.code, qb::io::ssl::error::stream_truncated) << told(client);
            EXPECT_EQ(client.message, "unexpected eof while reading") << told(client);
            EXPECT_EQ(client.messages, mid_stream ? 1u : 0u);
        }
}

// A reset tells its system error, as before.
TEST_F(TlsCloseNotify, APeersResetIsToldItsSystemError) {
    for (const int version : {0, TLS1_2_VERSION}) {
        SCOPED_TRACE(version ? "TLS 1.2" : "TLS 1.3");
        RawContext context{RawContext::role::server, version};
        RawPeer    peer{context, RawContext::role::server};
        TlsClient  client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
        client.start();
        ASSERT_TRUE(peer.write("hello\n"));
        ASSERT_TRUE(pump_while_not([&] { return client.messages == 1u; }, kWithinTheLinger)) << "the client read nothing";
        end_the_stream(peer, PeerEnd::reset);
        ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }, kWithinTheLinger)) << "the client was never told";
        EXPECT_EQ(client.reason, 0) << told(client);
        EXPECT_EQ(client.code, std::error_code(ECONNRESET, std::system_category())) << told(client);
    }
}

// A FATAL alert the peer sent -- its OpenSSL refused a record of the session -- is told OpenSSL's error, the alert named
// in `message`; never the clean end it was told, which `SSL_RECEIVED_SHUTDOWN` would not tell apart from a close_notify.
TEST_F(TlsCloseNotify, APeersFatalAlertIsToldTheAlertNeverACleanEnd) {
    for (const int version : {0, TLS1_2_VERSION}) {
        SCOPED_TRACE(version ? "TLS 1.2" : "TLS 1.3");
        RawContext context{RawContext::role::server, version};
        RawPeer    peer{context, RawContext::role::server};
        TlsClient  client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
        client.start();
        ASSERT_TRUE(peer.write("hello\n"));
        ASSERT_TRUE(pump_while_not([&] { return client.messages == 1u; }, kWithinTheLinger)) << "the client read nothing";
        const std::string note = end_the_stream(peer, PeerEnd::fatal_alert);
        ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }, kWithinTheLinger)) << "the client was never told";
        std::cout << "[  OPENSSL ] " << name(PeerEnd::fatal_alert) << " (" << note << "): " << told(client) << '\n';
        EXPECT_EQ(client.reason, 0) << told(client);
        EXPECT_EQ(&client.code.category(), &qb::io::ssl::openssl_category()) << told(client);
        EXPECT_EQ(openssl_reason(client.code), SSL_R_SSLV3_ALERT_BAD_RECORD_MAC) << told(client);
        EXPECT_NE(client.message.find("alert bad record mac"), std::string::npos) << told(client);
    }
}

// A record the client cannot decrypt -- octets the peer wrote outside TLS, then its FIN -- is told OpenSSL's error, never
// a clean end: the SSL library's reason, "decryption failed or bad record mac" -- not the provider's
// entry some lines queue before it (OpenSSL 4.1.1: "bad decrypt"; 3.5: "cipher operation failed" over TLS 1.2, none
// over TLS 1.3), nor the "record layer failure" 3.2 and later raise after it (Huly QB-1284).
TEST_F(TlsCloseNotify, ARecordTheClientCannotDecryptIsToldOpenSslsError) {
    for (const int version : {0, TLS1_2_VERSION}) {
        SCOPED_TRACE(version ? "TLS 1.2" : "TLS 1.3");
        RawContext context{RawContext::role::server, version};
        RawPeer    peer{context, RawContext::role::server};
        TlsClient  client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
        client.start();
        ASSERT_TRUE(peer.write("hello\n"));
        ASSERT_TRUE(pump_while_not([&] { return client.messages == 1u; }, kWithinTheLinger)) << "the client read nothing";
        end_the_stream(peer, PeerEnd::refused_record);
        ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }, kWithinTheLinger)) << "the client was never told";
        std::cout << "[  OPENSSL ] " << name(PeerEnd::refused_record) << ": " << told(client) << '\n';
        EXPECT_EQ(client.reason, 0) << told(client);
        EXPECT_EQ(&client.code.category(), &qb::io::ssl::openssl_category()) << told(client);
        EXPECT_EQ(openssl_reason(client.code), SSL_R_DECRYPTION_FAILED_OR_BAD_RECORD_MAC) << told(client);
        EXPECT_NE(client.code, qb::io::ssl::error::stream_truncated) << told(client);
        EXPECT_FALSE(client.message.empty()) << told(client);
        EXPECT_NE(client.message.rfind("qb.ssl error", 0), 0u) << "a code OpenSSL has no reason for: " << told(client);
    }
}

// An application that sets `SSL_OP_IGNORE_UNEXPECTED_EOF` -- curl's and nginx's choice -- reads a FIN without the peer's
// close_notify as the clean end it asked for: OpenSSL answers it SSL_ERROR_ZERO_RETURN.
TEST_F(TlsCloseNotify, AStreamCutWithIgnoreUnexpectedEofSetIsTheCleanEndItAskedFor) {
    for (const int version : {0, TLS1_2_VERSION}) {
        SCOPED_TRACE(version ? "TLS 1.2" : "TLS 1.3");
        RawContext context{RawContext::role::server, version};
        RawPeer    peer{context, RawContext::role::server};
        TlsClient  client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
        SSL_set_options(client.transport().ssl_handle(), SSL_OP_IGNORE_UNEXPECTED_EOF);
        client.start();
        ASSERT_TRUE(peer.write("hello\n"));
        ASSERT_TRUE(pump_while_not([&] { return client.messages == 1u; }, kWithinTheLinger)) << "the client read nothing";
        end_the_stream(peer, PeerEnd::fin);
        ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }, kWithinTheLinger)) << "the client was never told";
        EXPECT_EQ(client.reason, 0) << told(client);
        EXPECT_FALSE(client.code) << told(client);
    }
}

// A write OpenSSL fails with an error of its own on its queue (SSL_ERROR_SSL; this side's close_notify not sent) is told
// that error. Raised here by the socket's BIO, as a TLS layer under OpenSSL's would.
TEST_F(TlsCloseNotify, AWriteThatFailsWithAnErrorOfOpenSslsOwnIsToldThatError) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsClient  client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    ASSERT_NO_FATAL_FAILURE(inject_once::install(client.transport().ssl_handle(), true));
    inject_once::fail_write_in_tls = true;
    client.publish(LAST);
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }, kWithinTheLinger)) << "the client was never told";
    EXPECT_FALSE(inject_once::fail_write_in_tls) << "the case proves nothing: no write met the error";
    EXPECT_EQ(client.reason, 0) << told(client);
    EXPECT_EQ(&client.code.category(), &qb::io::ssl::openssl_category()) << told(client);
    EXPECT_EQ(openssl_reason(client.code), SSL_R_BAD_LENGTH) << "not the error the BIO raised: " << told(client);
    EXPECT_EQ(client.message, "bad length") << told(client);
}

// A write -- or a read -- OpenSSL fails with no system error set (SSL_ERROR_SYSCALL, errno 0) is told an error, never a
// clean end: what OpenSSL queued for it, else `qb::io::ssl::error::unspecified_system_error` -- and
// `unspecified_system_error` too for a system error of 0 on its queue, which OpenSSL 3.2's record layer queues for a
// write (4.1, measured) and 3.0's does not: the third shape queues it itself, so that every version holds that arm.
TEST_F(TlsCloseNotify, AWriteOrAReadThatFailsWithNoSystemErrorIsToldAnErrorNeverACleanEnd) {
    for (const int shape : {0, 1, 2}) {
        const bool writes = shape != 1;
        SCOPED_TRACE(shape == 0 ? "a write" : shape == 1 ? "a read" : "a write, a system error of 0 queued");
        RawContext context{RawContext::role::server};
        RawPeer    peer{context, RawContext::role::server};
        TlsClient  client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
        client.start();
        pump(20ms);
        ASSERT_NO_FATAL_FAILURE(inject_once::install(client.transport().ssl_handle(), writes));
        if (shape == 2) {
            inject_once::fail_write_with_sys0 = true;
            client.publish(LAST);
        } else if (writes) {
            inject_once::fail_write_silently = true;
            client.publish(LAST);
        } else {
            inject_once::fail_read_silently = true;
            ASSERT_TRUE(peer.write("hello\n"));
        }
        ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }, kWithinTheLinger)) << "the client was never told";
        EXPECT_FALSE(shape == 2 ? inject_once::fail_write_with_sys0
                     : writes   ? inject_once::fail_write_silently
                                : inject_once::fail_read_silently)
            << "the case proves nothing: no call met the failure";
        if (shape == 2) {
            EXPECT_EQ(client.code, qb::io::ssl::error::unspecified_system_error) << "a system error of 0 queued: " << told(client);
        }
        std::cout << "[  OPENSSL ] " << (writes ? "write" : "read") << " failed with no system error: " << told(client) << '\n';
        EXPECT_EQ(client.reason, 0) << told(client);
        EXPECT_TRUE(client.code) << "told a clean end: " << told(client);
        EXPECT_TRUE(&client.code.category() == &qb::io::ssl::openssl_category() || client.code == qb::io::ssl::error::unspecified_system_error)
            << told(client);
        EXPECT_FALSE(client.message.empty()) << told(client);
        EXPECT_NE(client.message.rfind("qb.ssl error", 0), 0u) << "a code OpenSSL has no reason for: " << told(client);
    }
}

// A TLS failure is told only where a call's own error is. A lingering session whose peer read its reply and its
// close_notify -- nothing left unread, so no reset -- then cut the stream with its FIN alone, or sent a record the
// session refuses, meets that failure in its linger: its transport RECORDS it (asserted: the case proves something),
// and the session is told the clean end it told before -- a linger tells no call's error (its transport is never
// asked unconditionally). The first form of this case closed the peer with the
// close_notify unread: a reset, a socket error, nothing recorded -- it held nothing.
TEST_F(TlsCloseNotify, ALingeringSessionThatMeetsATlsFailureIsToldNoFailure) {
    for (const PeerEnd how : {PeerEnd::fin, PeerEnd::refused_record}) {
        SCOPED_TRACE(name(how));
        state = State{};
        RawContext context{RawContext::role::client};
        RawPeer    peer{context, RawContext::role::client};
        ASSERT_NO_FATAL_FAILURE(connect_to_server(peer));
        ASSERT_TRUE(peer.write("cad\n"));
        const TlsEnd end = peer.read_to_end(kWithinTheLinger); // the reply, the session's close_notify and its FIN: nothing unread
        ASSERT_EQ(end.received, LAST);
        ASSERT_TRUE(end.clean()) << "the case proves nothing: the session sent no close_notify -- " << end.text();
        pump(50ms);
        ASSERT_EQ(state.destroyed, 0) << "the case proves nothing: the session did not linger";
        end_the_stream(peer, how);
        ASSERT_TRUE(pump_while_not([&] { return state.destroyed == 1; }, kWithinTheLinger)) << "the lingering session outlived its peer";
        EXPECT_NE(state.recorded, 0) << "the case proves nothing: the transport recorded no TLS failure in the linger";
        EXPECT_EQ(state.disconnected, 1);
        EXPECT_EQ(state.told_reason, 0);
        EXPECT_EQ(state.told_error, 0) << "a TLS failure met in a linger was told: a call's error is told nowhere there";
        server.reset();
    }
}

// A lingering TLS session asked for a write pass with nothing queued -- `ready_to_write()`, a `publish()` with no
// operand -- is told no second `eos` (3.3.0 told one at every pass of its loop).
TEST_F(TlsCloseNotify, ALingeringSessionAskedForAWritePassWithNothingQueuedIsToldNoSecondEos) {
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    ASSERT_NO_FATAL_FAILURE(connect_to_server(peer));
    ASSERT_TRUE(peer.write("cad\n"));
    const TlsEnd end = peer.read_to_end(kWithinTheLinger, LAST.size());
    ASSERT_EQ(end.received, LAST);
    pump(50ms);
    ASSERT_EQ(state.destroyed, 0) << "the case proves nothing: the session did not linger";
    ASSERT_EQ(state.eos, 1) << "the delivery's own eos was not told: the case proves nothing";
    for (const bool empty_publish : {false, true}) {
        for (auto &[id, session] : server->sessions()) {
            if (empty_publish)
                session->publish();
            else
                session->ready_to_write();
        }
        const auto until = steady::now() + 100ms;
        while (steady::now() < until) {
            qb::io::async::run(EVRUN_NOWAIT);
            std::this_thread::sleep_for(1ms);
        }
    }
    EXPECT_EQ(state.eos, 1) << "a lingering session was told eos at every pass of its loop";
    EXPECT_EQ(state.destroyed, 0) << "the session stopped lingering";
}

// A lingering TLS session whose bound elapses while its loop's thread is away ends there, asked for a write pass with
// nothing queued or not, and tells what the control tells, its bound elapsed with no ask.
TEST_F(TlsCloseNotify, ALingeringSessionWhoseBoundElapsesWhileItsLoopIsAwayEndsAskedOrNot) {
    Told control{};
    for (const int shape : {0, 1, 2}) {
        SCOPED_TRACE(shape == 0 ? "control: not asked" : shape == 1 ? "ready_to_write()" : "an empty publish()");
        RawContext context{RawContext::role::client};
        RawPeer    peer{context, RawContext::role::client};
        ASSERT_NO_FATAL_FAILURE(lingering_session_asked(
            peer,
            [shape](auto &session) {
                if (shape == 1)
                    session.ready_to_write();
                else if (shape == 2)
                    session.publish();
            },
            true));
        EXPECT_EQ(state.destroyed, 1) << "the lingering session outlived its bound";
        if (shape == 0)
            control = told_end();
        else
            EXPECT_TRUE(told_end() == control) << "not the control's end: disconnected " << state.disconnected << ", reason "
                                               << state.told_reason << ", error " << state.told_error << ", eos " << state.eos;
        server.reset();
    }
    EXPECT_EQ(control, (Told{1, 1, 0, 0, 1})) << "the control's end: its bound, reason 0, no error, the delivery's eos";
}

// A lingering TLS session asked for a write pass at every pass of its loop ends at its bound.
TEST_F(TlsCloseNotify, ALingeringSessionAskedAtEveryPassEndsAtItsBound) {
    for (const int period : {1, 10, 100}) {
        SCOPED_TRACE("asked every " + std::to_string(period) + " pass(es)");
        RawContext context{RawContext::role::client};
        RawPeer    peer{context, RawContext::role::client};
        ASSERT_NO_FATAL_FAILURE(lingering_session_asked(peer, [](auto &) {}, false, 100ms, false));
        const auto until  = steady::now() + kHangBound;
        int        passes = 0;
        while (steady::now() < until && state.destroyed == 0) {
            if (passes % period == 0)
                for (auto &[id, session] : server->sessions())
                    session->ready_to_write();
            qb::io::async::run(EVRUN_NOWAIT);
            ++passes;
            std::this_thread::sleep_for(1ms);
        }
        EXPECT_EQ(told_end(), (Told{1, 1, 0, 0, 1})) << "the lingering session outlived its bound, or ended otherwise: disconnected "
                                                     << state.disconnected << ", eos " << state.eos << ", after " << passes << " passes";
        server.reset();
    }
}

// A lingering TLS session asked once for a write pass with nothing queued is dispatched NO more until its peer -- its
// close_notify and its FIN -- or its bound, then ends as it would have unasked. The asked write pass is waited for, then
// the passes that must dispatch nothing are counted, the bound a minute away; with a bound of 300 ms, which may fall
// between any two passes, all that is dispatched to the end is.
TEST_F(TlsCloseNotify, ALingeringSessionAskedOnceIsDispatchedNoMoreUntilItsPeerOrItsBound) {
    const auto ask = [](auto &session) {
        session.ready_to_write();
    };
    {
        SCOPED_TRACE("ended by its peer");
        RawContext context{RawContext::role::client};
        RawPeer    peer{context, RawContext::role::client};
        ASSERT_NO_FATAL_FAILURE(lingering_session_asked(peer, ask, false, 60s, false));
        ASSERT_EQ(first_events(), 1u) << "the asked write pass, and nothing with it";
        ASSERT_EQ(state.destroyed, 0) << "the session's end came before its peer's";
        EXPECT_EQ(events_in(100), 0u) << "the lingering session was dispatched with nothing to read and nothing to write";
        end_the_stream(peer, PeerEnd::close_notify);
        EXPECT_TRUE(pump_while_not([&] { return state.destroyed == 1; }, kWithinTheLinger))
            << "the lingering session outlived its peer's close";
        EXPECT_EQ(told_end(), (Told{1, 1, 0, 0, 1})) << "disconnected " << state.disconnected << ", eos " << state.eos;
        server.reset();
    }
    {
        SCOPED_TRACE("ended by its bound");
        RawContext context{RawContext::role::client};
        RawPeer    peer{context, RawContext::role::client};
        ASSERT_NO_FATAL_FAILURE(lingering_session_asked(peer, ask, false, 300ms, false));
        std::size_t events = 0;
        for (int pass = 0; pass < 5000 && state.destroyed == 0; ++pass) {
            events += events_in(1);
            std::this_thread::sleep_for(1ms);
        }
        EXPECT_EQ(state.destroyed, 1) << "the lingering session outlived its bound";
        EXPECT_LE(events, 3u) << "more than the asked write pass, the bound and the session's end";
        EXPECT_EQ(told_end(), (Told{1, 1, 0, 0, 1})) << "disconnected " << state.disconnected << ", eos " << state.eos;
        server.reset();
    }
}

// ────────────────── a handshake that does not complete tells why ─────────────────────────────────────────

namespace tls_close_notify_test {

/// How a raw peer -- plain TCP, nothing of TLS -- ends a handshake qb's side has begun.
enum class HandshakeEnd {
    close_notify,     ///< a close_notify alert in the clear, the connection left open
    close_notify_fin, ///< the same, then its FIN
    fatal_alert_fin,  ///< a FATAL alert in the clear (handshake_failure), then its FIN
    reset,            ///< a reset
    fin,              ///< its FIN alone
    fin_ignoring_eof  ///< its FIN alone, qb's side setting SSL_OP_IGNORE_UNEXPECTED_EOF
};

const char *
name(HandshakeEnd how) {
    switch (how) {
        case HandshakeEnd::close_notify:
            return "close_notify, the connection left open";
        case HandshakeEnd::close_notify_fin:
            return "close_notify, then FIN";
        case HandshakeEnd::fatal_alert_fin:
            return "a fatal alert, then FIN";
        case HandshakeEnd::reset:
            return "reset";
        case HandshakeEnd::fin:
            return "FIN alone";
        case HandshakeEnd::fin_ignoring_eof:
            return "FIN alone, SSL_OP_IGNORE_UNEXPECTED_EOF set";
    }
    return "?";
}

/// The raw peer ends the handshake `how`. An alert before any key is sent in the clear: alert, TLS 1.2 on the wire.
void
end_the_handshake(qb::io::tcp::socket &raw, HandshakeEnd how) {
    const unsigned char close_notify[] = {0x15, 0x03, 0x03, 0x00, 0x02, 0x01, 0x00}; // warning, close_notify
    const unsigned char fatal_alert[]  = {0x15, 0x03, 0x03, 0x00, 0x02, 0x02, 0x28}; // fatal, handshake_failure
    switch (how) {
        case HandshakeEnd::close_notify:
        case HandshakeEnd::close_notify_fin:
            EXPECT_EQ(qb::io::socket::send(raw.native_handle(), reinterpret_cast<const char *>(close_notify), 7), 7);
            if (how == HandshakeEnd::close_notify_fin)
                static_cast<void>(::shutdown(raw.native_handle(), QB_SD_SEND));
            break;
        case HandshakeEnd::fatal_alert_fin:
            EXPECT_EQ(qb::io::socket::send(raw.native_handle(), reinterpret_cast<const char *>(fatal_alert), 7), 7);
            static_cast<void>(::shutdown(raw.native_handle(), QB_SD_SEND));
            break;
        case HandshakeEnd::reset: {
            ::linger hard{};
            hard.l_onoff  = 1;
            hard.l_linger = 0;
            static_cast<void>(raw.set_optval(SOL_SOCKET, SO_LINGER, hard));
            raw.close(QB_SD_NONE); // no shutdown first: its FIN would come before the reset, and be read
            break;
        }
        case HandshakeEnd::fin:
        case HandshakeEnd::fin_ignoring_eof:
            static_cast<void>(::shutdown(raw.native_handle(), QB_SD_SEND));
            break;
    }
}

/// What a handshake ended `how` is told: the error of the call that failed, never the teardown's,
/// never a clean end.
void
expect_told(std::error_code const &code, std::string const &message, HandshakeEnd how, std::string const &what) {
    switch (how) {
        case HandshakeEnd::close_notify:
        case HandshakeEnd::close_notify_fin:
            EXPECT_EQ(code, qb::io::ssl::error::handshake_not_completed) << what;
            EXPECT_NE(message.find("close_notify"), std::string::npos) << "the message says which end it was: " << what;
            break;
        case HandshakeEnd::fatal_alert_fin:
            EXPECT_EQ(&code.category(), &qb::io::ssl::openssl_category()) << what;
            EXPECT_EQ(openssl_reason(code), SSL_R_SSLV3_ALERT_HANDSHAKE_FAILURE) << what;
            EXPECT_NE(message.find("alert handshake failure"), std::string::npos) << what;
            break;
        case HandshakeEnd::reset:
            EXPECT_EQ(code, std::error_code(ECONNRESET, std::system_category())) << "the reset, not the teardown's: " << what;
            break;
        case HandshakeEnd::fin:
            EXPECT_EQ(code, qb::io::ssl::error::stream_truncated) << what;
            break;
        case HandshakeEnd::fin_ignoring_eof:
            EXPECT_EQ(code, qb::io::ssl::error::handshake_not_completed) << what;
            EXPECT_NE(message.find("end of stream"), std::string::npos) << "the message says which end it was: " << what;
            break;
    }
}

/// qb's client begins its handshake against `raw`, a plain TCP peer the listener accepts: its ClientHello leaves and
/// is read. With `ignore_eof`, its SSL object sets SSL_OP_IGNORE_UNEXPECTED_EOF first.
void
begin_client_handshake(std::uint16_t port, qb::io::tcp::listener &listener, TlsClient &client, qb::io::tcp::socket &raw, bool ignore_eof) {
    client.transport().set_insecure();
    const int ret = client.transport().n_connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
    ASSERT_TRUE(ret == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno()));
    if (ignore_eof)
        SSL_set_options(client.transport().ssl_handle(), SSL_OP_IGNORE_UNEXPECTED_EOF);
    ASSERT_EQ(listener.accept(raw), qb::io::SocketStatus::Done);
    ASSERT_GE(client.transport().handshake_status(), 0) << "the first step of the client's handshake failed";
    client.start();
    pump(30ms); // the ClientHello leaves
    char sink[4096];
    ASSERT_EQ(raw.set_nonblocking(true), 0);
    while (qb::io::socket::recv(raw.native_handle(), sink, sizeof(sink)) > 0) {
    }
}

/// A certificate callback that asks to be called again: OpenSSL suspends the call for it (SSL_ERROR_WANT_X509_LOOKUP),
/// an answer of `SSL_get_error()` qb never resumes.
int
suspend_certificate(SSL *, void *) {
    return -1;
}

/// A verification that takes any certificate: the raw server asks for the client's, and gets none.
int
accept_any_certificate(int, X509_STORE_CTX *) {
    return 1;
}

/// The raw server asks for the client's certificate: a server that does names its session context, or OpenSSL ends
/// its handshake with an internal error ("session id context uninitialized").
void
asks_for_the_clients_certificate(RawPeer &peer) {
    static const unsigned char context[] = {'q', 'b'};
    SSL_set_session_id_context(peer.ssl, context, sizeof(context));
    SSL_set_verify(peer.ssl, SSL_VERIFY_PEER, accept_any_certificate);
}

/// TLS 1.2: the raw server asks `client`, connected to it, for a renegotiation that requests the client's certificate;
/// the client's certificate callback suspends -- the call that reaches it meets SSL_ERROR_WANT_X509_LOOKUP.
void
renegotiation_asking_for_a_certificate(RawPeer &peer, qb::io::tcp::ssl::socket &client) {
    SSL_set_cert_cb(client.ssl_handle(), suspend_certificate, nullptr);
    asks_for_the_clients_certificate(peer);
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1) << "the peer could not ask for a renegotiation";
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent";
}

/// The thread's error, spelled: its value and the system's text for it.
std::string
spelled(int error) {
    return std::to_string(error) + " (" + std::error_code(error, std::system_category()).message() + ")";
}

/// What a socket recorded, for a failure message.
std::string
recorded(qb::io::tcp::ssl::socket const &socket) {
    const std::error_code code = socket.tls_failure();
    return std::string("recorded ") + code.category().name() + " " + std::to_string(code.value()) + " \"" + socket.tls_failure_message() + "\"";
}

} // namespace tls_close_notify_test

// A handshake the peer ends is told why, the error of the call that failed -- never the teardown's (`disconnect()` is a
// `shutdown()`, which macOS fails with ENOTCONN after the peer's FIN or its reset), never a clean end, whoever ended it
// and however: the peer's close_notify, and its FIN when the application set
// SSL_OP_IGNORE_UNEXPECTED_EOF -- `qb::io::ssl::error::handshake_not_completed`, the message saying which end --; a
// fatal alert, OpenSSL's error; a reset, ECONNRESET; a FIN alone, a truncation. Each was told reason 0 and no error, or
// ENOTCONN, before this fix and in 3.3.0 but the FIN alone. The client's side.
TEST_F(TlsCloseNotify, AHandshakeThePeerEndsIsToldWhyNeverACleanEnd) {
    for (const HandshakeEnd how :
         {HandshakeEnd::close_notify, HandshakeEnd::close_notify_fin, HandshakeEnd::fatal_alert_fin, HandshakeEnd::reset, HandshakeEnd::fin,
          HandshakeEnd::fin_ignoring_eof}) {
        SCOPED_TRACE(name(how));
        qb::io::tcp::socket raw;
        TlsClient           client;
        ASSERT_NO_FATAL_FAILURE(begin_client_handshake(port, listener, client, raw, how == HandshakeEnd::fin_ignoring_eof));
        end_the_handshake(raw, how);
        ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }, kWithinTheLinger)) << "the client was never told";
        std::cout << "[  OPENSSL ] a client's handshake, " << name(how) << ": " << told(client) << "; system_error() "
                  << client.system_error_of() << '\n';
        EXPECT_FALSE(client.transport().handshake_complete()) << "the case proves nothing: the handshake completed";
        EXPECT_EQ(client.reason, 0) << told(client);
        expect_told(client.code, client.message, how, told(client));
        raw.close();
    }
}

// Under SSL_OP_IGNORE_UNEXPECTED_EOF OpenSSL answers the peer's close_notify and its FIN alike; the socket's BIO tells
// which (BIO_eof()), its 0 as surely as its 1: a close_notify -- with or without the FIN after it
// -- is named the peer's close_notify, a FIN alone its end of stream. A read BIO that is not a socket's -- a wrapping BIO
// -- says neither surely: the message keeps both. The client's side; before this fix a close_notify read the hedge.
TEST_F(TlsCloseNotify, AHandshakeEndUnderIgnoreUnexpectedEofIsNamedAsTheSocketsBioTellsIt) {
    struct row {
        HandshakeEnd how;
        bool         wrapped;
        char const  *message;
    };
    constexpr char const *close_notify  = "handshake not completed: the peer's close_notify";
    constexpr char const *end_of_stream = "handshake not completed: the peer's end of stream (SSL_OP_IGNORE_UNEXPECTED_EOF)";
    constexpr char const *either = "handshake not completed: the peer's close_notify or its end of stream (SSL_OP_IGNORE_UNEXPECTED_EOF)";
    for (auto const &[how, wrapped, message] :
         {row{HandshakeEnd::close_notify, false, close_notify}, row{HandshakeEnd::close_notify_fin, false, close_notify},
          row{HandshakeEnd::fin, false, end_of_stream}, row{HandshakeEnd::close_notify, true, either}}) {
        SCOPED_TRACE(std::string(name(how)) + (wrapped ? ", a wrapping read BIO" : ""));
        qb::io::tcp::socket raw;
        TlsClient           client;
        ASSERT_NO_FATAL_FAILURE(begin_client_handshake(port, listener, client, raw, true));
        if (wrapped)
            inject_once::install(client.transport().ssl_handle(), false); // forwards every read: nothing planted
        end_the_handshake(raw, how);
        ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }, kWithinTheLinger)) << "the client was never told";
        EXPECT_EQ(client.code, qb::io::ssl::error::handshake_not_completed) << told(client);
        EXPECT_EQ(client.message, message) << told(client);
        raw.close();
    }
}

// The same, on the server's side: a client of qb's TLS server ends the handshake -- its close_notify or a fatal alert
// after its ClientHello; a reset, or a FIN before it (a health check that connects and leaves) --, and the session is
// told why.
TEST_F(TlsCloseNotify, AHandshakeTheClientEndsIsToldToTheSessionWhyNeverACleanEnd) {
    for (const HandshakeEnd how :
         {HandshakeEnd::close_notify, HandshakeEnd::close_notify_fin, HandshakeEnd::fatal_alert_fin, HandshakeEnd::reset, HandshakeEnd::fin,
          HandshakeEnd::fin_ignoring_eof}) {
        SCOPED_TRACE(name(how));
        state                       = State{};
        state.ignore_unexpected_eof = how == HandshakeEnd::fin_ignoring_eof;
        ASSERT_NO_FATAL_FAILURE(start_server());
        // An alert is read once the session has the client's ClientHello -- before it, OpenSSL refuses any record but a
        // handshake's ("unexpected message") --: a raw OpenSSL client sends its ClientHello (TLS 1.2, where an alert in
        // the clear is a record of the handshake), then its alert on the bare socket. The other ends come before it.
        const bool hello = how == HandshakeEnd::close_notify || how == HandshakeEnd::close_notify_fin || how == HandshakeEnd::fatal_alert_fin;
        RawContext context{RawContext::role::client, TLS1_2_VERSION};
        RawPeer    peer{context, RawContext::role::client};
        ASSERT_EQ(peer.tcp.connect_v4("127.0.0.1", server_port), qb::io::SocketStatus::Done);
        if (hello) {
            ASSERT_NO_FATAL_FAILURE(peer.attach());
            ASSERT_EQ(peer.handshake_step(), 0) << "the raw client's ClientHello was not sent";
        }
        pump(30ms); // the session is accepted, and answers a ClientHello; its handshake waits for its client
        ASSERT_EQ(state.destroyed, 0) << "the case proves nothing: the session ended before its client did";
        ASSERT_EQ(state.hooked, state.ignore_unexpected_eof) << "the case proves nothing: the option was not set";
        end_the_handshake(peer.tcp, how);
        ASSERT_TRUE(pump_while_not([&] { return state.destroyed == 1; }, kWithinTheLinger)) << "the session never ended";
        const std::string what = std::string("told reason ") + std::to_string(state.told_reason) + ", " + state.told_code.category().name()
                                 + " " + std::to_string(state.told_code.value()) + " \"" + state.told_message + "\"";
        std::cout << "[  OPENSSL ] a session's handshake, " << name(how) << ": " << what << '\n';
        EXPECT_EQ(state.disconnected, 1);
        EXPECT_EQ(state.told_reason, 0) << what;
        expect_told(state.told_code, state.told_message, how, what);
        server.reset();
    }
}

// What a server session is told for the ends a public TLS port meets every day (measured:
// each told reason 0 and no error in 3.3.0): plain HTTP sent to the TLS port, OpenSSL's "http request"; a
// client that completes its handshake and leaves without close_notify, a truncation. The others are the case above.
TEST_F(TlsCloseNotify, AServerSessionIsToldThePlainTextAndTheCutStreamOfItsClients) {
    for (const bool http : {true, false}) {
        SCOPED_TRACE(http ? "plain HTTP on the TLS port" : "a handshake, then FIN without close_notify");
        state = State{};
        if (http) {
            ASSERT_NO_FATAL_FAILURE(start_server());
            qb::io::tcp::socket raw;
            ASSERT_EQ(raw.connect_v4("127.0.0.1", server_port), qb::io::SocketStatus::Done);
            const std::string_view request = "GET / HTTP/1.0\r\n\r\n";
            ASSERT_EQ(qb::io::socket::send(raw.native_handle(), request.data(), static_cast<int>(request.size())),
                      static_cast<int>(request.size()));
            ASSERT_TRUE(pump_while_not([&] { return state.destroyed == 1; }, kWithinTheLinger)) << "the session never ended";
            raw.close();
        } else {
            RawContext context{RawContext::role::client};
            RawPeer    peer{context, RawContext::role::client};
            ASSERT_NO_FATAL_FAILURE(connect_to_server(peer));
            pump(30ms);
            static_cast<void>(::shutdown(peer.tcp.native_handle(), QB_SD_SEND));
            ASSERT_TRUE(pump_while_not([&] { return state.destroyed == 1; }, kWithinTheLinger)) << "the session never ended";
        }
        const std::string what =
            std::string(state.told_code.category().name()) + " " + std::to_string(state.told_code.value()) + " \"" + state.told_message + "\"";
        std::cout << "[  OPENSSL ] a session, " << (http ? "plain HTTP" : "FIN after the handshake") << ": " << what << '\n';
        EXPECT_EQ(state.told_reason, 0) << what;
        if (http) {
            EXPECT_EQ(&state.told_code.category(), &qb::io::ssl::openssl_category()) << what;
            EXPECT_EQ(openssl_reason(state.told_code), SSL_R_HTTP_REQUEST) << what;
        } else {
            EXPECT_EQ(state.told_code, qb::io::ssl::error::stream_truncated) << what;
        }
        server.reset();
    }
}

// A handshake OpenSSL suspends for a callback qb does not resume -- a certificate callback that asks to be called again:
// SSL_ERROR_WANT_X509_LOOKUP -- is told `qb::io::ssl::error::unexpected_result`, Boost.Asio's name, the answer named in
// the message; never the clean end or the teardown's error it was told.
// The client's side (the raw server asks for its certificate) and the session's (its callback runs at the ClientHello).
TEST_F(TlsCloseNotify, AHandshakeSuspendedForACallbackQbDoesNotResumeIsToldAnUnexpectedResult) {
    for (const bool session : {false, true}) {
        SCOPED_TRACE(session ? "a session's handshake" : "a client's handshake");
        state = State{};
        std::error_code code;
        std::string     message;
        if (!session) {
            RawContext context{RawContext::role::server};
            RawPeer    peer{context, RawContext::role::server};
            asks_for_the_clients_certificate(peer);
            TlsClient client;
            client.transport().set_insecure();
            const int ret = client.transport().n_connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
            ASSERT_TRUE(ret == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno()));
            SSL_set_cert_cb(client.transport().ssl_handle(), suspend_certificate, nullptr);
            ASSERT_EQ(listener.accept(peer.tcp), qb::io::SocketStatus::Done);
            ASSERT_NO_FATAL_FAILURE(peer.attach());
            ASSERT_GE(client.transport().handshake_status(), 0) << "the first step of the client's handshake failed";
            client.start();
            const auto deadline = steady::now() + kWithinTheLinger;
            while (client.disconnected_events == 0u && steady::now() < deadline) {
                qb::io::async::run(EVRUN_NOWAIT);
                static_cast<void>(peer.handshake_step());
                std::this_thread::sleep_for(1ms);
            }
            ASSERT_EQ(client.disconnected_events, 1u) << "the client was never told";
            code    = client.code;
            message = client.message;
            EXPECT_EQ(client.reason, 0) << told(client);
        } else {
            state.suspend_certificate = true;
            RawContext context{RawContext::role::client};
            RawPeer    peer{context, RawContext::role::client};
            ASSERT_NO_FATAL_FAILURE(start_server());
            ASSERT_EQ(peer.tcp.connect_v4("127.0.0.1", server_port), qb::io::SocketStatus::Done);
            ASSERT_NO_FATAL_FAILURE(peer.attach());
            const auto deadline = steady::now() + kWithinTheLinger;
            while (state.destroyed == 0 && steady::now() < deadline) {
                qb::io::async::run(EVRUN_NOWAIT);
                static_cast<void>(peer.handshake_step());
                std::this_thread::sleep_for(1ms);
            }
            ASSERT_EQ(state.destroyed, 1) << "the session never ended";
            ASSERT_TRUE(state.hooked) << "the case proves nothing: the callback was not set";
            code    = state.told_code;
            message = state.told_message;
            EXPECT_EQ(state.told_reason, 0);
            server.reset();
        }
        const std::string what = std::string(code.category().name()) + " " + std::to_string(code.value()) + " \"" + message + "\"";
        std::cout << "[  OPENSSL ] " << (session ? "a session's" : "a client's") << " handshake suspended: " << what << '\n';
        EXPECT_EQ(code, qb::io::ssl::error::unexpected_result) << what;
        EXPECT_NE(message.find("SSL_ERROR_WANT_X509_LOOKUP"), std::string::npos) << "the answer named: " << what;
    }
}

// A READ OpenSSL suspends for a callback qb does not resume -- a renegotiation (TLS 1.2) that asks for the client's
// certificate, its callback asking to be called again -- returns -1 with the marker and records
// `qb::io::ssl::error::unexpected_result`: it returned -1 with the thread's error untouched, whatever an earlier call
// left -- 0 here, read as a clean end.
TEST_F(TlsCloseNotify, AReadSuspendedForACallbackQbDoesNotResumeIsToldAnUnexpectedResult) {
    RawContext               context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    ASSERT_NO_FATAL_FAILURE(renegotiation_asking_for_a_certificate(peer, client));
    char       octet = 0, sink = 0;
    int        ret      = 0;
    const auto deadline = steady::now() + kWithinTheLinger;
    while (steady::now() < deadline) {
        qb::io::socket::set_last_errno(0); // what an earlier call of the thread may leave
        if ((ret = client.read(&octet, 1)) != 0)
            break;
        ERR_clear_error();
        static_cast<void>(SSL_read(peer.ssl, &sink, 1)); // the peer takes the ClientHello and answers it
        std::this_thread::sleep_for(1ms);
    }
    const int error = qb::io::socket::get_last_errno();
    std::cout << "[  OPENSSL ] a read suspended: " << ret << ", the thread's error " << spelled(error) << ", " << recorded(client) << '\n';
    ASSERT_EQ(ret, -1) << "the case proves nothing: the read never ended";
    EXPECT_EQ(error, qb::io::ssl::failure_marker) << "the read's own end not told: " << spelled(error);
    EXPECT_EQ(client.tls_failure(), qb::io::ssl::error::unexpected_result) << recorded(client);
    EXPECT_NE(client.tls_failure_message().find("SSL_ERROR_WANT_X509_LOOKUP"), std::string::npos) << recorded(client);
    client.close();
}

// A WRITE OpenSSL suspends the same way -- the renegotiation's next step made by the write, the request already in the
// socket -- returns -1 with the marker and records `unexpected_result`: it returned -1 with the error the write
// cleared before it, 0, a clean end.
TEST_F(TlsCloseNotify, AWriteSuspendedForACallbackQbDoesNotResumeIsToldAnUnexpectedResult) {
    RawContext               context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    ASSERT_NO_FATAL_FAILURE(renegotiation_asking_for_a_certificate(peer, client));
    char       octet = 0, sink = 0;
    const auto deadline = steady::now() + kWithinTheLinger;
    while (!SSL_in_init(client.ssl_handle()) && steady::now() < deadline) {
        ASSERT_EQ(client.read(&octet, 1), 0) << "the client read something other than the HelloRequest";
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_EQ(SSL_in_init(client.ssl_handle()), 1) << "the case proves nothing: the client never answered the request";
    int ret = 0;
    while (steady::now() < deadline) {
        for (int i = 0; i < 20; ++i) { // the peer takes the ClientHello and answers it: its request reaches the socket
            ERR_clear_error();
            static_cast<void>(SSL_read(peer.ssl, &sink, 1));
            std::this_thread::sleep_for(1ms);
        }
        if ((ret = client.write("x", 1)) != 0)
            break;
    }
    const int error = qb::io::socket::get_last_errno();
    std::cout << "[  OPENSSL ] a write suspended: " << ret << ", the thread's error " << spelled(error) << ", " << recorded(client) << '\n';
    ASSERT_EQ(ret, -1) << "the case proves nothing: the write never ended";
    EXPECT_EQ(error, qb::io::ssl::failure_marker) << "the write's own end not told: " << spelled(error);
    EXPECT_EQ(client.tls_failure(), qb::io::ssl::error::unexpected_result) << recorded(client);
    EXPECT_NE(client.tls_failure_message().find("SSL_ERROR_WANT_X509_LOOKUP"), std::string::npos) << recorded(client);
    client.close();
}

// ──────────────────────── the arms of the record, a case each ───────────────────────────────────────────────

// A write that fails with a system error OpenSSL queued, the thread's own error cleared after it -- what a Windows
// host can meet, its last error cleared by a successful Win32 call -- is told that system error, as OpenSSL saw it.
TEST_F(TlsCloseNotify, AWriteWhoseSystemErrorOnlyOpenSslKeptIsToldThatError) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    TlsClient  client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    ASSERT_NO_FATAL_FAILURE(inject_once::install(client.transport().ssl_handle(), true));
    inject_once::fail_write_queuing = ECONNRESET;
    client.publish(LAST);
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }, kWithinTheLinger)) << "the client was never told";
    EXPECT_EQ(inject_once::fail_write_queuing, 0) << "the case proves nothing: no write met the error";
    EXPECT_EQ(client.reason, 0) << told(client);
    EXPECT_EQ(client.code, std::error_code(ECONNRESET, std::system_category())) << told(client);
    EXPECT_EQ(client.message, std::system_category().message(ECONNRESET)) << told(client);
}

// The two categories: their names and every value's message, and OpenSSL's reason for a code in "qb.ssl".
TEST(TlsErrorCategories, NameAndMessageOfEveryValueAndOfAnOpenSslCode) {
    auto const &stream = qb::io::ssl::stream_category();
    EXPECT_STREQ(stream.name(), "qb.ssl.stream");
    EXPECT_EQ(std::error_code(qb::io::ssl::error::stream_truncated).message(), "stream truncated");
    EXPECT_EQ(std::error_code(qb::io::ssl::error::unspecified_system_error).message(), "unspecified system error");
    EXPECT_EQ(std::error_code(qb::io::ssl::error::unexpected_result).message(), "unexpected result");
    EXPECT_EQ(std::error_code(qb::io::ssl::error::handshake_not_completed).message(), "handshake not completed");
    EXPECT_EQ(stream.message(0), "qb.ssl.stream error") << "a value it does not define";
    EXPECT_EQ(&std::error_code(qb::io::ssl::error::stream_truncated).category(), &stream);
    auto const &openssl = qb::io::ssl::openssl_category();
    EXPECT_STREQ(openssl.name(), "qb.ssl");
    EXPECT_EQ(openssl.message(static_cast<int>(ERR_PACK(ERR_LIB_SSL, 0, SSL_R_CERTIFICATE_VERIFY_FAILED))), "certificate verify failed");
    EXPECT_EQ(openssl.message(static_cast<int>(ERR_PACK(ERR_LIB_USER, 0, 4095))),
              "qb.ssl error " + std::to_string(ERR_PACK(ERR_LIB_USER, 0, 4095)))
        << "no reason: the code";
    EXPECT_FALSE(std::error_code(qb::io::ssl::error::stream_truncated) == std::errc::protocol_error) << "no condition is claimed";
}

// A socket forgets its last connection's failure when another begins on it: a client connected again (a
// truncation, then a second life ended by close_notify, is told a clean end), and a socket given
// another SSL object (`init()`).
TEST_F(TlsCloseNotify, ASocketForgetsItsLastConnectionsFailureWhenAnotherBegins) {
    TlsClient client;
    {
        RawContext context{RawContext::role::server};
        RawPeer    peer{context, RawContext::role::server};
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
        client.start();
        pump(20ms);
        end_the_stream(peer, PeerEnd::fin);
        ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }, kWithinTheLinger));
        EXPECT_EQ(client.code, qb::io::ssl::error::stream_truncated) << told(client);
        EXPECT_EQ(client.transport().tls_failure(), qb::io::ssl::error::stream_truncated) << "the record is kept after the end";
    }
    {
        RawContext context{RawContext::role::server};
        RawPeer    peer{context, RawContext::role::server};
        client.reset_for_reuse();
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
        EXPECT_FALSE(client.transport().tls_failure()) << "the first life's failure outlived the reconnect";
        client.start();
        pump(20ms);
        end_the_stream(peer, PeerEnd::close_notify);
        ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 2u; }, kWithinTheLinger));
        EXPECT_EQ(client.reason, 0) << told(client);
        EXPECT_FALSE(client.code) << told(client);
    }
    {
        RawContext               context{RawContext::role::server};
        RawPeer                  peer{context, RawContext::role::server};
        qb::io::tcp::ssl::socket socket;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, socket));
        end_the_stream(peer, PeerEnd::fin);
        char       octet    = 0;
        const auto deadline = steady::now() + 2s;
        while (socket.read(&octet, 1) != -1 && steady::now() < deadline)
            std::this_thread::sleep_for(1ms);
        ASSERT_EQ(socket.tls_failure(), qb::io::ssl::error::stream_truncated) << "the case proves nothing: " << recorded(socket);
        RawContext own{RawContext::role::client};
        socket.init(SSL_new(own.ctx));
        EXPECT_FALSE(socket.tls_failure()) << "the last SSL object's failure outlived init(): " << recorded(socket);
        socket.close();
    }
}

// A handshake's read that fails with no system error set (SSL_ERROR_SYSCALL, errno 0) is told an error, never a
// clean end: what OpenSSL queued, else `unspecified_system_error`. Injected through the socket's BIO.
TEST_F(TlsCloseNotify, AHandshakeReadThatFailsWithNoSystemErrorIsToldAnErrorNeverACleanEnd) {
    qb::io::tcp::socket raw;
    TlsClient           client;
    ASSERT_NO_FATAL_FAILURE(begin_client_handshake(port, listener, client, raw, false));
    ASSERT_NO_FATAL_FAILURE(inject_once::install(client.transport().ssl_handle(), false));
    inject_once::fail_read_silently = true;
    ASSERT_EQ(qb::io::socket::send(raw.native_handle(), "x", 1), 1); // readable: the handshake reads
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }, kWithinTheLinger)) << "the client was never told";
    EXPECT_FALSE(inject_once::fail_read_silently) << "the case proves nothing: no read met the failure";
    std::cout << "[  OPENSSL ] a handshake's read failed with no system error: " << told(client) << '\n';
    EXPECT_EQ(client.reason, 0) << told(client);
    EXPECT_TRUE(client.code) << "told a clean end: " << told(client);
    EXPECT_TRUE(client.code == qb::io::ssl::error::unspecified_system_error || &client.code.category() == &qb::io::ssl::openssl_category())
        << told(client);
    raw.close();
}

// A read of a session OpenSSL has ended -- a record it refused --, made again with no system error set: never a
// clean end, never a "try again". OpenSSL 4 refuses it with SSL_ERROR_SSL and nothing queued (told the session aborted:
// 4.1.0, measured); OpenSSL 3 with SSL_ERROR_SYSCALL (told `unspecified_system_error`: 3.0.13 and 3.5.9, measured).
TEST_F(TlsCloseNotify, AReadOfASessionOpenSslEndedIsToldAnErrorNeverACleanEnd) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    end_the_stream(peer, PeerEnd::refused_record);
    char       octet    = 0;
    int        ret      = 0;
    const auto deadline = steady::now() + 2s;
    while ((ret = client.read(&octet, 1)) != -1 && steady::now() < deadline)
        std::this_thread::sleep_for(1ms);
    ASSERT_EQ(ret, -1) << "the case proves nothing: the record was not refused";
    ASSERT_EQ(&client.tls_failure().category(), &qb::io::ssl::openssl_category()) << recorded(client);
    const std::error_code cause = client.tls_failure();
    const int             first = qb::io::socket::get_last_errno();
    // Made again with what an earlier call of the thread may leave in its error -- another connection's reset, a wait's
    // deadline, a write's broken pipe, never 0 (the one value both arms replace): the read reads no slot it did not
    // write, and tells what the first failure told (Huly QB-1284).
    for (const int before : std::initializer_list<int>{ECONNRESET, ETIMEDOUT, EPIPE}) {
        qb::io::socket::set_last_errno(before);
        ret             = client.read(&octet, 1);
        const int error = qb::io::socket::get_last_errno();
        std::cout << "[  OPENSSL ] " << OpenSSL_version(OPENSSL_VERSION) << ": a read of a session it ended, the thread's error "
                  << spelled(before) << " before: " << ret << ", the thread's error " << spelled(error) << " (the first read told "
                  << spelled(first) << "), " << recorded(client) << '\n';
        EXPECT_EQ(ret, -1);
        EXPECT_NE(error, 0) << "read as a clean end";
        EXPECT_FALSE(qb::io::socket::not_recv_error(error)) << "read as a try again: " << spelled(error);
        EXPECT_NE(error, before) << "the read made again told the error the thread held before it";
        EXPECT_EQ(error, first) << "the read made again told another value than the first failure";
        // The first failure is the cause: the read made again does not replace it (OpenSSL 3 answers it
        // SSL_ERROR_SYSCALL with nothing queued, `unspecified_system_error`; OpenSSL 4 keeps it).
        EXPECT_EQ(client.tls_failure(), cause) << "the read made again replaced the cause: " << recorded(client);
    }
    client.close();
}

// The handshake's completion belongs to a connection: a socket moved from answers it false -- no descriptor, no session
// --, and a socket closed with close() alone, then connected again, answers 0 to handshake_status() until its new peer
// has spoken. The move copied the flag and left it; close() kept it, and a connect again was told complete before any
// handshake -- a connector would have delivered it connected (3.3.0 too, Huly QB-1284).
TEST_F(TlsCloseNotify, AHandshakesCompletionEndsWithAMoveAndWithAClose) {
    {
        RawContext               context{RawContext::role::server};
        RawPeer                  peer{context, RawContext::role::server};
        qb::io::tcp::ssl::socket from;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, from));
        ASSERT_TRUE(from.handshake_complete()) << "the case proves nothing: the handshake did not complete";
        qb::io::tcp::ssl::socket to{std::move(from)};
        EXPECT_FALSE(from.handshake_complete()) << "a socket moved from, with no descriptor and no session, says its handshake is complete";
        EXPECT_TRUE(to.handshake_complete()) << "the socket moved to lost the completion";
        qb::io::tcp::ssl::socket assigned;
        assigned = std::move(to);
        EXPECT_FALSE(to.handshake_complete()) << "a socket move-assigned from says its handshake is complete";
        EXPECT_TRUE(assigned.handshake_complete());
        assigned.close();
    }
    {
        RawContext               context{RawContext::role::server};
        RawPeer                  peer{context, RawContext::role::server};
        qb::io::tcp::ssl::socket client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
        ASSERT_TRUE(client.handshake_complete()) << "the case proves nothing: the handshake did not complete";
        client.close(); // the first connection ends: close() alone, no disconnect()
        const int ret = client.n_connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
        ASSERT_TRUE(ret == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno())) << "the second connect did not start";
        qb::io::tcp::socket mute; // accepts and says nothing: no TLS at all on this connection
        ASSERT_EQ(listener.accept(mute), qb::io::SocketStatus::Done);
        std::this_thread::sleep_for(20ms);
        const int status = client.handshake_status();
        EXPECT_EQ(status, 0) << "a handshake no peer answered is told " << (status == 1 ? "complete" : "failed: " + recorded(client));
        EXPECT_FALSE(client.handshake_complete());
        client.disconnect();
        client.close();
        mute.close();
    }
}

// A handshake step made again after the handshake failed -- a certificate refused -- reads no slot it did not write: it
// tells what the first failure told, whatever the thread held before it (Huly QB-1284).
TEST_F(TlsCloseNotify, AHandshakeStepMadeAgainAfterItsFailureTellsTheFirstFailure) {
    for (const int before : std::initializer_list<int>{ECONNRESET, ETIMEDOUT, EPIPE}) {
        SCOPED_TRACE("the thread's error before the step made again: " + spelled(before));
        RawContext               context{RawContext::role::server};
        RawPeer                  peer{context, RawContext::role::server};
        qb::io::tcp::ssl::socket client; // verifies: the test's certificate is self-signed
        const int                ret = client.n_connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
        ASSERT_TRUE(ret == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno()));
        ASSERT_EQ(listener.accept(peer.tcp), qb::io::SocketStatus::Done);
        ASSERT_NO_FATAL_FAILURE(peer.attach());
        int        ours     = 0;
        const auto deadline = steady::now() + kWithinTheLinger;
        while ((ours = client.handshake_status()) == 0 && steady::now() < deadline) {
            static_cast<void>(peer.handshake_step());
            std::this_thread::sleep_for(1ms);
        }
        ASSERT_EQ(ours, -1) << "the case proves nothing: the certificate was not refused";
        const int  first = qb::io::socket::get_last_errno();
        const auto cause = client.tls_failure();
        qb::io::socket::set_last_errno(before);
        ours            = client.handshake_status();
        const int error = qb::io::socket::get_last_errno();
        std::cout << "[  OPENSSL ] " << OpenSSL_version(OPENSSL_VERSION) << ": handshake_status() told " << spelled(first)
                  << "; made again after " << spelled(before) << ": " << ours << ", the thread's error " << spelled(error) << ", "
                  << recorded(client) << '\n';
        EXPECT_EQ(ours, -1);
        EXPECT_NE(error, before) << "the step made again told the error the thread held before it";
        EXPECT_EQ(error, first) << "the step made again told another value than the first failure";
        EXPECT_EQ(client.tls_failure(), cause) << "the step made again replaced the cause: " << recorded(client);
        client.close();
    }
}

namespace tls_close_notify_test {

/// `client`'s stream cut by `peer` -- its FIN, no `close_notify` -- and read to its end: `client` records
/// `stream_truncated`.
void
cut_and_read(RawPeer &peer, qb::io::tcp::ssl::socket &client) {
    end_the_stream(peer, PeerEnd::fin);
    char       octet    = 0;
    const auto deadline = steady::now() + 2s;
    while (client.read(&octet, 1) != -1 && steady::now() < deadline)
        std::this_thread::sleep_for(1ms);
    ASSERT_EQ(client.tls_failure(), qb::io::ssl::error::stream_truncated) << "the case proves nothing: " << recorded(client);
}

/// What a moved-from TLS socket answers: none of what it held -- no descriptor, no SSL object, no failure.
void
expect_moved_from(qb::io::tcp::ssl::socket const &source, char const *how) {
    EXPECT_FALSE(source.tls_failure()) << "the source of the " << how << " still answers the failure: " << recorded(source);
    EXPECT_EQ(source.tls_failure_message(), "") << how;
    EXPECT_FALSE(source.is_open()) << how;
    EXPECT_EQ(source.ssl_handle(), nullptr) << how;
}

} // namespace tls_close_notify_test

// The peer's close_notify is the one clean end of a read, whatever error an earlier call of the thread left: the read
// that meets it reads no slot. The read BIO here leaves ECONNRESET after the read that brought the
// alert -- as a call that failed before it would; the socket BIO's own read clears the thread's error before its recv,
// which is why a plant under read-ahead stayed clean (measured on OpenSSL 4.1.0 and 3.5.9). Before this fix the
// arm kept an error that was not a would-block: the clean end read as a reset.
TEST_F(TlsCloseNotify, ACleanEndIsCleanWhateverErrorAnEarlierCallLeft) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    inject_once::install(client.ssl_handle(), false);
    inject_once::leave_after_read = ECONNRESET;
    EXPECT_GE(peer.close_notify(), 0) << "the peer's close_notify was not sent";
    char       octet    = 0;
    int        ret      = 0;
    const auto deadline = steady::now() + 2s;
    while ((ret = client.read(&octet, 1)) == 0 && steady::now() < deadline)
        std::this_thread::sleep_for(1ms);
    const int error               = qb::io::socket::get_last_errno();
    inject_once::leave_after_read = 0;
    EXPECT_EQ(ret, -1) << "the close_notify was not read";
    EXPECT_EQ(error, 0) << "the clean end read as " << spelled(error);
    EXPECT_FALSE(client.tls_failure()) << recorded(client);
    client.close();
}

// The move constructor and the move assignment carry the record, one owner:
// the destination answers the failure, the moved-from socket none -- as it holds no descriptor and no SSL
// object. Before this fix the source kept answering it, three integers copied.
TEST_F(TlsCloseNotify, AMovedSocketCarriesItsFailureItsSourceAnswersNone) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(cut_and_read(peer, client));
    qb::io::tcp::ssl::socket moved(std::move(client));
    EXPECT_EQ(moved.tls_failure(), qb::io::ssl::error::stream_truncated) << "the move constructor lost it: " << recorded(moved);
    EXPECT_EQ(moved.tls_failure_message(), "unexpected eof while reading") << recorded(moved);
    EXPECT_TRUE(moved.is_open());
    expect_moved_from(client, "move constructor");
    moved.close();
}

TEST_F(TlsCloseNotify, AMoveAssignedSocketCarriesItsFailureItsSourceAnswersNone) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(cut_and_read(peer, client));
    qb::io::tcp::ssl::socket assigned;
    assigned = std::move(client);
    EXPECT_EQ(assigned.tls_failure(), qb::io::ssl::error::stream_truncated) << "the move assignment lost it: " << recorded(assigned);
    EXPECT_EQ(assigned.tls_failure_message(), "unexpected eof while reading") << recorded(assigned);
    EXPECT_TRUE(assigned.is_open());
    expect_moved_from(client, "move assignment");
    assigned.close();
}

// ──────────────── the connector tells what failed it ───────────────────────────────────────────────────────────────

namespace tls_close_notify_test {

/// What a connect's completion was handed, read in its callback: the thread's error first, then the socket.
struct Completion {
    bool            called = false;
    bool            open   = true;
    int             error  = -1;
    std::error_code failure;
    std::string     message;

    [[nodiscard]] std::string
    text() const {
        return std::string("socket open ") + (open ? "1" : "0") + ", the thread's error " + spelled(error) + ", tls_failure "
               + failure.category().name() + " " + std::to_string(failure.value()) + " \"" + message + "\"";
    }
};

/// The completion of a callback-form connect: it reads the thread's error before anything else, then the socket it is
/// handed, and closes one that connected.
auto
complete_into(Completion &completion) {
    return [&completion](qb::io::tcp::ssl::socket &&socket) {
        completion.error   = qb::io::socket::get_last_errno();
        completion.called  = true;
        completion.open    = socket.is_open();
        completion.failure = socket.tls_failure();
        completion.message = socket.tls_failure_message();
        if (socket.is_open())
            socket.close();
    };
}

/// Accepts the next connection of `listener`, in either mode, which it keeps: one that does not block may be told of the
/// connection after its client is (Huly QB-1486).
[[nodiscard]] bool
takes_the_next(qb::io::tcp::listener &listener, qb::io::tcp::socket &taken) {
    const auto deadline = steady::now() + 5s;
    while (listener.accept(taken) != qb::io::SocketStatus::Done) {
        if (steady::now() >= deadline)
            return false;
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

/// The raw server accepts the connector's connection from `listener` and answers its handshake until `done`.
template <typename Done>
void
serve_the_handshake(qb::io::tcp::listener &listener, RawPeer &peer, Done &&done) {
    pump(20ms); // the connect is under way: the kernel completes it into the listener's backlog
    ASSERT_TRUE(takes_the_next(listener, peer.tcp));
    ASSERT_NO_FATAL_FAILURE(peer.attach());
    const auto deadline    = steady::now() + 4s;
    bool       theirs_done = false;
    while (!done() && steady::now() < deadline) {
        qb::io::async::run(EVRUN_NOWAIT);
        if (!theirs_done)
            theirs_done = peer.handshake_step() != 0;
        std::this_thread::sleep_for(1ms);
    }
}

/// A client socket whose first handshake step cannot be built: TLS 1.3 alone, and no TLS 1.3 cipher suite. OpenSSL
/// fails it before a byte is sent.
qb::io::tcp::ssl::socket
socket_that_cannot_say_hello() {
    auto context = qb::io::ssl::Context::client();
    SSL_CTX_set_min_proto_version(context.native(), TLS1_3_VERSION);
    SSL_CTX_set_max_proto_version(context.native(), TLS1_3_VERSION);
    SSL_CTX_set_ciphersuites(context.native(), "");
    return qb::io::tcp::ssl::socket{std::move(context)};
}

} // namespace tls_close_notify_test

// A handshake that fails under the async connector -- how a client connects -- hands its callback a socket that is
// NEVER open and carries the failure: `tls_failure()`, `tls_failure_message()`. It handed an empty socket, the record
// destroyed with the connector's own, the thread's error the connector's teardown's (ENOTCONN on macOS).
// The thread's error in the callback is the handshake call's own, `qb::io::ssl::failure_marker` -- by decision.
// Its twin, which does not verify, connects: an open socket, nothing
// recorded.
TEST_F(TlsCloseNotify, AHandshakeThatFailsUnderTheConnectorHandsBackASocketNeverOpenThatSaysWhy) {
    for (const bool verify : {true, false}) {
        SCOPED_TRACE(verify ? "verifies: the certificate is refused" : "the twin, which does not verify: it connects");
        RawContext context{RawContext::role::server};
        RawPeer    peer{context, RawContext::role::server};
        Completion completion;
        qb::io::async::tcp::connect<qb::io::tcp::ssl::socket>(std::vector<qb::io::endpoint>{qb::io::endpoint{"127.0.0.1", port}},
                                                              std::string("localhost"), complete_into(completion), 60s, verify);
        ASSERT_NO_FATAL_FAILURE(serve_the_handshake(listener, peer, [&] { return completion.called; }));
        ASSERT_TRUE(completion.called) << "the connector never completed";
        std::cout << "[ CONNECT  ] " << (verify ? "a certificate refused: " : "the twin: ") << completion.text() << '\n';
        if (!verify) {
            EXPECT_TRUE(completion.open);
            EXPECT_FALSE(completion.failure) << completion.text();
            continue;
        }
        EXPECT_FALSE(completion.open) << "the socket of a failed handshake is open";
        EXPECT_EQ(&completion.failure.category(), &qb::io::ssl::openssl_category()) << completion.text();
        EXPECT_EQ(openssl_reason(completion.failure), SSL_R_CERTIFICATE_VERIFY_FAILED) << completion.text();
        EXPECT_EQ(completion.message.rfind("certificate verify failed", 0), 0u) << completion.text();
        EXPECT_NE(completion.message.find("self-signed"), std::string::npos) << "the verification's own reason: " << completion.text();
        EXPECT_EQ(completion.error, qb::io::ssl::failure_marker) << "the handshake's own error, by decision: " << completion.text();
    }
}

// The same where the handshake fails at its FIRST step, before a byte is sent -- a client OpenSSL cannot build a
// ClientHello for --: through the loop when the TCP connect is in progress, and on the connector's direct path, a TCP
// connect done at once (an AF_UNIX one on POSIX; Windows reports it from the loop) whose handshake fails there
// (`deliver_failure()`).
TEST_F(TlsCloseNotify, AHandshakeThatCannotBeginUnderTheConnectorSaysWhyOnTheLoopsPathAndTheDirectOne) {
    std::vector<std::pair<std::string, qb::io::endpoint>> targets{{"TCP, the loop's path", qb::io::endpoint{"127.0.0.1", port}}};
    const qb::io::test::unix_socket_path                  at("tls-no-hello");
    qb::io::tcp::listener                                 unix_listener;
    ASSERT_EQ(unix_listener.listen_un(at.path), qb::io::SocketStatus::Done);
    targets.emplace_back("AF_UNIX", qb::io::endpoint().as_un(at.path.c_str()));
    for (auto const &[what, target] : targets) {
        SCOPED_TRACE(what);
        Completion completion;
        qb::io::async::tcp::connect(socket_that_cannot_say_hello(), std::vector<qb::io::endpoint>{target}, std::string("localhost"),
                                    complete_into(completion), 60s, false);
        ASSERT_TRUE(pump_while_not([&] { return completion.called; }, kWithinTheLinger)) << "the connector never completed";
        std::cout << "[ CONNECT  ] no ClientHello, " << what << ": " << completion.text() << '\n';
        EXPECT_FALSE(completion.open);
        EXPECT_EQ(&completion.failure.category(), &qb::io::ssl::openssl_category()) << completion.text();
        EXPECT_FALSE(completion.message.empty()) << completion.text();
        EXPECT_EQ(completion.error, qb::io::ssl::failure_marker) << completion.text();
    }
}

// A connect whose handshake the peer resets, or whose deadline elapses in the handshake, hands its callback the
// connect's own error -- ECONNRESET, ETIMEDOUT --, never the connector's teardown's, and a socket that recorded nothing:
// a socket error is told by the system's error alone.
TEST_F(TlsCloseNotify, AHandshakeUnderTheConnectorThatIsResetOrTimesOutTellsItsCallbackTheConnectsOwnError) {
    for (const bool reset : {true, false}) {
        SCOPED_TRACE(reset ? "the peer resets inside the handshake" : "the deadline elapses inside the handshake");
        Completion completion;
        qb::io::async::tcp::connect<qb::io::tcp::ssl::socket>(std::vector<qb::io::endpoint>{qb::io::endpoint{"127.0.0.1", port}},
                                                              std::string("localhost"), complete_into(completion), reset ? 60s : 300ms, false);
        pump(20ms);
        qb::io::tcp::socket raw;
        ASSERT_EQ(listener.accept(raw), qb::io::SocketStatus::Done);
        pump(30ms); // the ClientHello arrives, unanswered
        if (reset)
            end_the_handshake(raw, HandshakeEnd::reset);
        ASSERT_TRUE(pump_while_not([&] { return completion.called; }, kWithinTheLinger)) << "the connector never completed";
        std::cout << "[ CONNECT  ] " << (reset ? "reset: " : "deadline: ") << completion.text() << '\n';
        EXPECT_FALSE(completion.open);
        EXPECT_EQ(completion.error, reset ? ECONNRESET : ETIMEDOUT) << completion.text();
        EXPECT_FALSE(completion.failure) << "a socket error recorded as TLS's: " << completion.text();
        raw.close();
    }
}

// The coroutine form: a handshake that fails resumes the `co_await` with an EMPTY optional, as documented -- and the
// awaiter tells why: `error()`, what the socket recorded, and `message()`, OpenSSL's reason.
// Unnamed, the form compiles and is empty on failure as before. Its twin connects: engaged, open, no error.
TEST_F(TlsCloseNotify, AHandshakeThatFailsUnderAnAwaitedConnectIsToldByItsAwaiter) {
    const qb::io::test::coroutine_scope_cleanup cleanup;
    for (const int shape : {0, 1, 2}) {
        SCOPED_TRACE(shape == 0 ? "a named awaiter" : shape == 1 ? "unnamed" : "the twin, which does not verify");
        RawContext                    context{RawContext::role::server};
        RawPeer                       peer{context, RawContext::role::server};
        bool                          done = false, engaged = true, open = false;
        std::error_code               error;
        std::string                   message;
        std::vector<qb::io::endpoint> endpoints{qb::io::endpoint{"127.0.0.1", port}};
        qb::io::async::coro_scheduler().spawn([&]() -> qb::io::async::task<void> {
            if (shape == 1) {
                auto socket = co_await qb::io::async::tcp::connect<qb::io::transport::stcp>(endpoints, "localhost", 60s);
                engaged     = socket.has_value();
            } else {
                auto op     = qb::io::async::tcp::connect<qb::io::transport::stcp>(endpoints, "localhost", 60s, shape == 0);
                auto socket = co_await op;
                engaged     = socket.has_value();
                open        = engaged && socket->is_open();
                error       = op.error();
                message     = op.message();
                if (open)
                    socket->close();
            }
            done = true;
        });
        ASSERT_NO_FATAL_FAILURE(serve_the_handshake(listener, peer, [&] { return done; }));
        ASSERT_TRUE(done) << "the awaited connect never resumed";
        const std::string what = std::string("engaged ") + (engaged ? "1" : "0") + ", error " + error.category().name() + " "
                                 + std::to_string(error.value()) + " \"" + message + "\"";
        std::cout << "[ CONNECT  ] co_await, " << (shape == 0 ? "named: " : shape == 1 ? "unnamed: " : "the twin: ") << what << '\n';
        if (shape == 2) {
            EXPECT_TRUE(engaged && open) << what;
            EXPECT_FALSE(error) << what;
            EXPECT_TRUE(message.empty()) << what;
            continue;
        }
        EXPECT_FALSE(engaged) << "a connect that failed resumed with a socket: " << what;
        if (shape == 0) {
            EXPECT_EQ(&error.category(), &qb::io::ssl::openssl_category()) << what;
            EXPECT_EQ(openssl_reason(error), SSL_R_CERTIFICATE_VERIFY_FAILED) << what;
            EXPECT_EQ(message.rfind("certificate verify failed", 0), 0u) << what;
        }
    }
}

// ─────────── an end told whatever the transport can say of it ─────────────────────────────────────────

namespace tls_close_notify_test {

/// Sockets of the application's own that hold qb's TLS socket, and say nothing of its record: one has neither member, one
/// has both and does not say that they are the record's -- they may be anything.
using socket_forwarding_no_record = qb::io::test::wrapped_tls_socket;
struct socket_with_namesakes_of_the_record : qb::io::test::wrapped_tls_socket {
    static inline int asked = 0;
    [[nodiscard]] std::error_code
    tls_failure() const {
        ++asked;
        return std::make_error_code(std::errc::owner_dead);
    }
    [[nodiscard]] std::string
    tls_failure_message() const {
        ++asked;
        return "its own";
    }
};

/// One that forwards the record, whose message cannot be built: an allocation that fails, planted in the transport.
struct socket_whose_message_cannot_be_built : qb::io::test::wrapped_tls_socket_with_record {
    [[nodiscard]] std::string
    tls_failure_message() const {
        throw std::bad_alloc();
    }
};

/// One that says that it forwards the record, and nothing else: the line is enough.
struct socket_that_forwards_the_record_alone : qb::io::test::wrapped_tls_socket_with_record {
    static constexpr bool
    is_secure() noexcept {
        return false;
    }
};

/// One built on qb's socket, with a member of the record's name for a use of its own.
struct socket_built_on_qbs : qb::io::tcp::ssl::socket {
    int tls_failure = 0, tls_failure_message = 0;
};

[[nodiscard]] inline qb::io::tcp::ssl::socket &
tls_of(qb::io::tcp::ssl::socket &socket) {
    return socket;
}
[[nodiscard]] inline qb::io::tcp::ssl::socket &
tls_of(qb::io::test::wrapped_tls_socket &socket) {
    return socket.tls();
}

template <typename Socket>
using own_transport = qb::io::test::tls_transport_of<Socket>;

/// A standalone client on that transport.
template <typename Socket>
class OwnTransportClient : public qb::io::async::tcp::client<OwnTransportClient<Socket>, own_transport<Socket>, void> {
public:
    using Protocol = qb::protocol::text::command<OwnTransportClient<Socket>>;

    std::size_t     disconnected_events = 0;
    std::error_code code;
    std::string     message = "untouched";

    void
    on(typename Protocol::message &&) {}

    void
    on(qb::io::async::event::disconnected &&event) {
        ++disconnected_events;
        code    = event.error_code;
        message = event.message;
    }
};

} // namespace tls_close_notify_test

// A transport of the application's own that holds the TLS socket and does not say that it forwards the record: the end
// its socket recorded -- a stream cut -- is told `std::errc::protocol_error` in `std::generic_category()`, a protocol
// error by name on every platform; it was the system category's text for the marker (EPROTO here, the C runtime's 134 on
// Windows, which `system_category()` reads as a Win32 error). A member of the record's name that it has is not asked.
template <typename Socket>
class TlsOwnTransport : public TlsCloseNotify {
protected:
    OwnTransportClient<Socket> client;
    void
    is_cut_by_its_peer() {
        RawContext context{RawContext::role::server};
        RawPeer    peer{context, RawContext::role::server};
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, tls_of(client.transport())));
        client.start();
        pump(20ms);
        end_the_stream(peer, PeerEnd::fin);
        ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }, kWithinTheLinger)) << "the client was never told";
        std::cout << "[  OWN TR  ] " << client.code.category().name() << " " << client.code.value() << " \"" << client.message << "\"\n";
    }
    void
    is_told_a_protocol_error() {
        EXPECT_EQ(&client.code.category(), &std::generic_category()) << client.code.category().name();
        EXPECT_EQ(client.code, std::errc::protocol_error);
        EXPECT_TRUE(client.message.empty()) << client.message;
    }
    void
    is_told_its_record() {
        EXPECT_EQ(client.code, qb::io::ssl::error::stream_truncated) << client.code.category().name() << " " << client.code.value();
        EXPECT_EQ(client.message, "unexpected eof while reading");
    }
};
using TlsOwnTransportWithNoRecord = TlsOwnTransport<socket_forwarding_no_record>;
TEST_F(TlsOwnTransportWithNoRecord, IsToldAProtocolErrorByName) {
    ASSERT_NO_FATAL_FAILURE(is_cut_by_its_peer());
    is_told_a_protocol_error();
}
using TlsOwnTransportWithNamesakes = TlsOwnTransport<socket_with_namesakes_of_the_record>;
TEST_F(TlsOwnTransportWithNamesakes, IsToldAProtocolErrorByNameAndIsNotAsked) {
    ASSERT_NO_FATAL_FAILURE(is_cut_by_its_peer());
    is_told_a_protocol_error();
    EXPECT_EQ(socket_with_namesakes_of_the_record::asked, 0);
}
using TlsOwnTransportWithItsRecord = TlsOwnTransport<qb::io::test::wrapped_tls_socket_with_record>;
TEST_F(TlsOwnTransportWithItsRecord, IsToldIt) {
    ASSERT_NO_FATAL_FAILURE(is_cut_by_its_peer());
    is_told_its_record();
}
using TlsOwnTransportThatForwardsAlone = TlsOwnTransport<socket_that_forwards_the_record_alone>;
TEST_F(TlsOwnTransportThatForwardsAlone, IsToldIt) {
    ASSERT_NO_FATAL_FAILURE(is_cut_by_its_peer());
    is_told_its_record();
}
using TlsOwnTransportBuiltOnQbs = TlsOwnTransport<socket_built_on_qbs>;
TEST_F(TlsOwnTransportBuiltOnQbs, IsToldTheRecordOfQbsSocket) {
    ASSERT_NO_FATAL_FAILURE(is_cut_by_its_peer());
    is_told_its_record();
}

// A plain transport's EPROTO is the system's: the marker is read only for a transport that tells
// TLS failures with it -- a TLS one, `is_secure()`, a transport of one's own over the TLS socket included (above). The
// marker was once read for every transport, and a plain TCP, UDP or pipe object's EPROTO -- Linux reports one for an
// ICMP parameter problem -- changed category. ECONNRESET is as it was; a TLS socket that tells the marker with no record is
// a protocol error by name, and one with a record its record, as before.
TEST(TlsMarker, APlainTransportsEprotoIsToldInTheSystemsCategory) {
    qb::io::tcp::socket plain;
    const auto          eproto = qb::io::async::detail::disconnected_of(plain, 0, EPROTO);
    EXPECT_EQ(&eproto.error_code.category(), &std::system_category()) << eproto.error_code.category().name();
    EXPECT_EQ(eproto.error_code, std::error_code(EPROTO, std::system_category()));
    const auto reset = qb::io::async::detail::disconnected_of(plain, 0, ECONNRESET);
    EXPECT_EQ(reset.error_code, std::error_code(ECONNRESET, std::system_category()));

    qb::io::tcp::ssl::socket tls;
    const auto               no_record = qb::io::async::detail::disconnected_of(tls, 0, qb::io::ssl::failure_marker);
    EXPECT_EQ(&no_record.error_code.category(), &std::generic_category()) << no_record.error_code.category().name();
    EXPECT_EQ(no_record.error_code, std::errc::protocol_error);
}

// An end whose message cannot be built -- an allocation that fails while the event is made, planted in a transport
// of one's own -- is told all the same, with its `error_code` and an empty `message`: the hook that built it inside
// `on(event::disconnected&&)`'s teardown threw, and the end was never told.
TEST_F(TlsCloseNotify, AnEndWhoseMessageCannotBeBuiltIsToldWithItsCodeAlone) {
    RawContext                                               context{RawContext::role::server};
    RawPeer                                                  peer{context, RawContext::role::server};
    OwnTransportClient<socket_whose_message_cannot_be_built> client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, tls_of(client.transport())));
    client.start();
    pump(20ms);
    end_the_stream(peer, PeerEnd::fin);
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }, kWithinTheLinger))
        << "the end whose message could not be built was never told";
    EXPECT_EQ(client.code, qb::io::ssl::error::stream_truncated) << client.code.category().name() << " " << client.code.value();
    EXPECT_TRUE(client.message.empty()) << client.message;
}

// ─────────── a record speaks of the connect that carries it ──────────────────────────────────

namespace tls_close_notify_test {

/// A STARTTLS negotiator whose peer declines TLS: its one step makes no system call and refuses.
struct declining_negotiator {
    static constexpr bool enabled = true;
    qb::io::async::tcp::starttls_action
    advance(qb::io::tcp::socket &, int) {
        return qb::io::async::tcp::starttls_action::fail;
    }
};

/// An AF_UNIX path nobody listens on, at the root of the file system: a directory every platform has. "/tmp" is the MSVC
/// CRT's <drive>:\tmp, which nothing guarantees exists -- a Windows runner answered a connect there WSAENETDOWN, a
/// Windows 11 host WSAECONNREFUSED. A connect to it fails at once, before any TLS.
std::string
a_path_nobody_listens_on() {
    std::string     path = "/qb-tls-nowhere-" + std::to_string(::getpid()) + ".sock";
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return path;
}

/// What this platform answers a plain socket's connect to `path` -- the thread's error after it --, measured: the code a
/// connect that fails there before TLS tells, whatever the platform's own (0 if that connect did not fail).
int
what_a_plain_connect_to(std::string const &path) {
    qb::io::tcp::socket plain;
    return plain.connect(qb::io::endpoint().as_un(path.c_str())) == 0 ? 0 : qb::io::socket::get_last_errno();
}

} // namespace tls_close_notify_test

namespace {

/// A socket that carries a record, as one kept after a failed connect does: a first connect whose certificate the client
/// refused (the raw peer's is self-signed, the connect verifies).
void
a_refused_first_life(qb::io::tcp::listener &listener, std::uint16_t port, qb::io::tcp::ssl::socket &kept) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    bool       called = false;
    qb::io::async::tcp::connect<qb::io::tcp::ssl::socket>(
        std::vector<qb::io::endpoint>{qb::io::endpoint{"127.0.0.1", port}}, std::string("localhost"),
        [&](qb::io::tcp::ssl::socket &&socket) {
            kept   = std::move(socket);
            called = true;
        },
        60s, true);
    ASSERT_NO_FATAL_FAILURE(serve_the_handshake(listener, peer, [&] { return called; }));
    ASSERT_TRUE(called);
    ASSERT_EQ(&kept.tls_failure().category(), &qb::io::ssl::openssl_category()) << "the case proves nothing: " << recorded(kept);
}

} // namespace

// A connect that fails before TLS began -- refused at once on a path nobody listens on -- tells its own failure, never the
// record of an earlier connection the socket carried: the callback's socket answers no TLS failure, the thread's error and
// the awaiter's error() are what a plain socket's connect to that path answers on this platform, measured first. The
// record is cleared where a connect BEGINS. Before this fix both told the earlier certificate refusal.
TEST_F(TlsCloseNotify, AConnectThatFailsBeforeTlsTellsNoEarlierLifesFailure) {
    const qb::io::test::coroutine_scope_cleanup cleanup;
    const std::string                           nowhere = a_path_nobody_listens_on();
    ASSERT_TRUE(std::filesystem::is_directory(std::filesystem::path(nowhere).parent_path())) << nowhere;
    const int nobody_listens_error = what_a_plain_connect_to(nowhere);
    ASSERT_NE(nobody_listens_error, 0) << "the case proves nothing: a plain connect to " << nowhere << " did not fail";
    qb::io::tcp::ssl::socket kept;
    ASSERT_NO_FATAL_FAILURE(a_refused_first_life(listener, port, kept));
    Completion second;
    qb::io::async::tcp::connect(std::move(kept), std::vector<qb::io::endpoint>{qb::io::endpoint().as_un(nowhere.c_str())},
                                std::string("localhost"), complete_into(second), 60s, false);
    ASSERT_TRUE(pump_while_not([&] { return second.called; }, kWithinTheLinger)) << "the connector never completed";
    EXPECT_EQ(second.error, nobody_listens_error) << second.text();
    EXPECT_FALSE(second.failure) << "an earlier connection's TLS failure told for a connect TLS never began: " << second.text();

    qb::io::tcp::ssl::socket another;
    ASSERT_NO_FATAL_FAILURE(a_refused_first_life(listener, port, another));
    bool            done = false, engaged = true;
    std::error_code error;
    qb::io::async::coro_scheduler().spawn([&]() -> qb::io::async::task<void> {
        auto op = qb::io::async::tcp::connect_with_socket<qb::io::transport::stcp>(std::move(another), qb::io::uri{"unix://" + nowhere}, 60s);
        auto socket = co_await op;
        engaged     = socket.has_value();
        error       = op.error();
        done        = true;
    });
    ASSERT_TRUE(pump_while_not([&] { return done; }, kWithinTheLinger)) << "the awaited connect never resumed";
    EXPECT_FALSE(engaged);
    EXPECT_EQ(error, std::error_code(nobody_listens_error, std::system_category()))
        << "told " << error.category().name() << " " << error.value();
}

// The same through a STARTTLS connect the peer declined: the connector clears the record in its run() -- that connect
// reaches the TLS socket only at its upgrade, never made here.
TEST_F(TlsCloseNotify, AStarttlsConnectThePeerDeclinedTellsNoEarlierLifesFailure) {
    qb::io::tcp::ssl::socket kept;
    ASSERT_NO_FATAL_FAILURE(a_refused_first_life(listener, port, kept));
    Completion completion;
    qb::io::async::tcp::starttls_connect<qb::io::tcp::ssl::socket, declining_negotiator>(
        std::move(kept), qb::io::uri{"tcp://127.0.0.1:" + std::to_string(port)}, complete_into(completion), 60s);
    ASSERT_TRUE(pump_while_not([&] { return completion.called; }, kWithinTheLinger)) << "the connector never completed";
    EXPECT_FALSE(completion.failure) << "an earlier connection's TLS failure told for a negotiation the peer declined: " << completion.text();
    qb::io::tcp::socket raw;
    static_cast<void>(listener.accept(raw));
    raw.close();
}

// Its twin: a second connect whose OWN handshake fails -- the peer ends the stream inside it -- records its own failure,
// never the first's (two causes, so that the case tells them apart: a certificate refused, then a stream cut).
TEST_F(TlsCloseNotify, ASecondConnectsOwnHandshakeFailureIsItsRecord) {
    qb::io::tcp::ssl::socket kept;
    ASSERT_NO_FATAL_FAILURE(a_refused_first_life(listener, port, kept));
    Completion second;
    qb::io::async::tcp::connect(std::move(kept), std::vector<qb::io::endpoint>{qb::io::endpoint{"127.0.0.1", port}}, std::string("localhost"),
                                complete_into(second), 60s, false);
    pump(20ms);
    qb::io::tcp::socket raw;
    ASSERT_EQ(listener.accept(raw), qb::io::SocketStatus::Done);
    // The client's hello read first: a socket closed with input unread ends with a reset (Windows sends one: the thread's
    // error 10054, no record), and the case is the end of the stream.
    ASSERT_EQ(raw.set_nonblocking(true), 0);
    std::size_t hello = 0;
    char        sink[4096];
    ASSERT_TRUE(pump_while_not(
        [&] {
            for (int n = 0; (n = raw.read(sink, sizeof sink)) > 0;)
                hello += static_cast<std::size_t>(n);
            return hello > 0;
        },
        1000ms))
        << "the client's hello never came";
    raw.close(); // its FIN inside the handshake: the client's first read meets the end of the stream
    ASSERT_TRUE(pump_while_not([&] { return second.called; }, kWithinTheLinger)) << "the connector never completed";
    EXPECT_TRUE(second.failure) << second.text();
    EXPECT_NE(&second.failure.category(), &qb::io::ssl::openssl_category()) << "the first connection's failure told: " << second.text();
}

// Every connect entry of the TLS socket clears the record before anything else: a socket that carries an earlier
// connection's failure, connected again where the connect fails before TLS -- a path nobody listens on, an empty host
// that resolves to nothing --, answers no TLS failure, whichever entry it took (one case per arm;
// the connector's run() clears for the cases above, and is not on these paths).
TEST_F(TlsCloseNotify, EveryConnectEntryClearsTheRecordOfAnEarlierConnection) {
    const std::string      nowhere = a_path_nobody_listens_on();
    const qb::io::endpoint un      = qb::io::endpoint().as_un(nowhere.c_str());
    const qb::io::uri      un_uri{"unix://" + nowhere};
    const qb::io::uri      no_host{"https://:" + std::to_string(port)};
    using entry = std::pair<char const *, std::function<int(qb::io::tcp::ssl::socket &)>>;
    std::vector<entry> const entries{
        {"connect(endpoint)", [&](qb::io::tcp::ssl::socket &s) { return s.connect(un, "localhost"); }},
        {"connect(endpoint, deadline)", [&](qb::io::tcp::ssl::socket &s) { return s.connect(un, "localhost", 1s); }},
        {"connect(endpoints)", [&](qb::io::tcp::ssl::socket &s) { return s.connect(std::vector<qb::io::endpoint>{un}, "localhost"); }},
        {"connect(endpoints, deadline)",
         [&](qb::io::tcp::ssl::socket &s) { return s.connect(std::vector<qb::io::endpoint>{un}, "localhost", 1s); }},
        {"connect(uri)", [&](qb::io::tcp::ssl::socket &s) { return s.connect(un_uri); }},
        {"connect(uri, deadline)", [&](qb::io::tcp::ssl::socket &s) { return s.connect(un_uri, 1s); }},
        {"connect_in, through connect_v4", [&](qb::io::tcp::ssl::socket &s) { return s.connect_v4("", port); }},
        {"connect_in with a deadline, through connect(uri, deadline)", [&](qb::io::tcp::ssl::socket &s) { return s.connect(no_host, 1s); }},
        {"n_connect(endpoint)", [&](qb::io::tcp::ssl::socket &s) { return s.n_connect(un, "localhost"); }},
        {"n_connect(uri)", [&](qb::io::tcp::ssl::socket &s) { return s.n_connect(un_uri); }},
        {"n_connect_in, through n_connect_v4", [&](qb::io::tcp::ssl::socket &s) { return s.n_connect_v4("", port); }},
    };
    for (auto const &[name, connect] : entries) {
        qb::io::tcp::ssl::socket kept;
        ASSERT_NO_FATAL_FAILURE(a_refused_first_life(listener, port, kept));
        EXPECT_NE(connect(kept), 0) << name << ": the case proves nothing, the connect did not fail";
        EXPECT_FALSE(kept.tls_failure()) << name << ": an earlier connection's failure kept: " << recorded(kept);
        kept.close();
    }
}

// A failure met with no failing call is told an error of qb's own, set where it
// is met -- never the error an earlier call of the thread left, another connection's, a sleep's.
namespace tls_close_notify_l1_test {

/// A client context that is not ok: trust() of a CA file that does not exist -- the socket fails closed.
qb::io::ssl::Context
a_context_that_is_not_ok() {
    auto context = qb::io::ssl::Context::client();
    context.trust("/nonexistent/qb-l1-no-such-ca.pem");
    return context;
}

/// A negotiator that agrees the upgrade before a byte is exchanged: the STARTTLS connect reaches the TLS setup at once.
struct upgrading_negotiator {
    static constexpr bool enabled = true;
    qb::io::async::tcp::starttls_action
    advance(qb::io::tcp::socket &, int) {
        return qb::io::async::tcp::starttls_action::upgrade;
    }
};

/// What a negotiator's own failing call left, seen by the negotiator itself right after the call.
inline int g_left_by_its_call = -1;

/// A negotiator that reads its peer's verdict: a would-block waits, anything else -- a reset, the peer's end of
/// stream -- fails, leaving the read's error (none for an end of stream: `tcp::socket::read()` clears it).
struct reading_negotiator {
    static constexpr bool enabled = true;
    qb::io::async::tcp::starttls_action
    advance(qb::io::tcp::socket &s, int) {
        char      verdict = 0;
        const int n       = s.read(&verdict, 1);
        if (n < 0 && qb::io::socket::not_recv_error(qb::io::socket::get_last_errno()))
            return qb::io::async::tcp::starttls_action::want_read;
        g_left_by_its_call = qb::io::socket::get_last_errno();
        return qb::io::async::tcp::starttls_action::fail;
    }
};

/// A negotiator that writes on a sending direction it shut itself: its write fails (EPIPE on POSIX).
struct shut_writer_negotiator {
    static constexpr bool enabled = true;
    qb::io::async::tcp::starttls_action
    advance(qb::io::tcp::socket &s, int) {
        static_cast<void>(::shutdown(s.native_handle(), QB_SD_SEND));
        const int n        = s.write("STLS", 4);
        g_left_by_its_call = qb::io::socket::get_last_errno();
        return n > 0 ? qb::io::async::tcp::starttls_action::want_write : qb::io::async::tcp::starttls_action::fail;
    }
};

/// A negotiator that gives up on a would-block: its read found nothing yet, and it decides to fail.
struct impatient_negotiator {
    static constexpr bool enabled = true;
    qb::io::async::tcp::starttls_action
    advance(qb::io::tcp::socket &s, int) {
        char octet = 0;
        static_cast<void>(s.read(&octet, 1));
        g_left_by_its_call = qb::io::socket::get_last_errno();
        return qb::io::async::tcp::starttls_action::fail;
    }
};

} // namespace tls_close_notify_l1_test

// The TLS setup refused before any handshake -- a client context that is not ok -- under a blocking connect, the
// connector (two TCP addresses; AF_UNIX) and a STARTTLS upgrade: -1 and the marker, never the error the thread held
// before; the record `ssl::error::setup_failed`, its message naming the context's reason where the socket holds it.
TEST_F(TlsCloseNotify, ATlsSetupTheContextRefusesIsToldItsOwnError) {
    namespace t        = tls_close_notify_l1_test;
    const auto context = t::a_context_that_is_not_ok();
    ASSERT_FALSE(context.ok()) << "the case proves nothing: the context is ok";
    ASSERT_EQ(listener.set_nonblocking(true), 0);
    // The list is typed: on Windows ECONNRESET and ETIMEDOUT are WSAECONNRESET and WSAETIMEDOUT, `long` constants
    // (config.h), and an untyped {0, ECONNRESET} deduces no element type there (MSVC C3535).
    for (const int before : std::initializer_list<int>{0, ECONNRESET, ETIMEDOUT}) {
        SCOPED_TRACE("the thread's error before: " + spelled(before));
        qb::io::tcp::ssl::socket client{context};
        qb::io::socket::set_last_errno(before);
        const int ret   = client.connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
        const int error = qb::io::socket::get_last_errno();
        EXPECT_EQ(ret, -1);
        EXPECT_EQ(error, qb::io::ssl::failure_marker) << spelled(error);
        EXPECT_EQ(client.tls_failure(), qb::io::ssl::error::setup_failed) << recorded(client);
        EXPECT_NE(client.tls_failure_message().find(context.error()), std::string::npos) << recorded(client);
        EXPECT_TRUE(client.is_open()) << "left as a failed handshake leaves it: shut down, its descriptor kept";
        client.close();
        qb::io::tcp::socket raw;
        while (listener.accept(raw) == qb::io::SocketStatus::Done)
            raw.close();
    }
    {
        Completion completion;
        qb::io::socket::set_last_errno(ECONNRESET);
        qb::io::async::tcp::connect(qb::io::tcp::ssl::socket{context},
                                    std::vector<qb::io::endpoint>{qb::io::endpoint{"127.0.0.1", port}, qb::io::endpoint{"127.0.0.1", port}},
                                    std::string("localhost"), complete_into(completion), 60s, true);
        ASSERT_TRUE(pump_while_not([&] { return completion.called; }, kWithinTheLinger)) << "the connector never completed";
        EXPECT_EQ(completion.error, qb::io::ssl::failure_marker) << completion.text();
        EXPECT_EQ(completion.failure, qb::io::ssl::error::setup_failed) << completion.text();
        EXPECT_FALSE(completion.message.empty()) << completion.text();
        std::cout << "[  SETUP   ] the connector, TCP: " << completion.text() << '\n';
    }
    {
        const qb::io::test::unix_socket_path at("tls-context");
        qb::io::tcp::listener                unix_listener;
        ASSERT_EQ(unix_listener.listen_un(at.path), qb::io::SocketStatus::Done);
        for (const int before : std::initializer_list<int>{0, ECONNRESET}) {
            Completion completion;
            qb::io::socket::set_last_errno(before);
            qb::io::async::tcp::connect(qb::io::tcp::ssl::socket{context},
                                        std::vector<qb::io::endpoint>{qb::io::endpoint().as_un(at.path.c_str())}, std::string("localhost"),
                                        complete_into(completion), 60s, true);
            ASSERT_TRUE(pump_while_not([&] { return completion.called; }, kWithinTheLinger)) << "the connector never completed";
            EXPECT_EQ(completion.error, qb::io::ssl::failure_marker) << "AF_UNIX, before " << spelled(before) << ": " << completion.text();
            EXPECT_EQ(completion.failure, qb::io::ssl::error::setup_failed) << completion.text();
        }
    }
    for (const int before : std::initializer_list<int>{0, ECONNRESET}) {
        Completion completion;
        qb::io::async::tcp::starttls_connect<qb::io::tcp::ssl::socket, t::upgrading_negotiator>(
            qb::io::tcp::ssl::socket{context}, qb::io::uri{"tcp://127.0.0.1:" + std::to_string(port)}, complete_into(completion), 60s);
        qb::io::socket::set_last_errno(before);
        ASSERT_TRUE(pump_while_not([&] { return completion.called; }, kWithinTheLinger)) << "the connector never completed";
        EXPECT_EQ(completion.error, qb::io::ssl::failure_marker) << "STARTTLS upgrade, before " << spelled(before) << ": " << completion.text();
        EXPECT_EQ(completion.failure, qb::io::ssl::error::setup_failed) << completion.text();
        qb::io::tcp::socket raw;
        while (listener.accept(raw) == qb::io::SocketStatus::Done)
            raw.close();
    }
}

// A TLS setup refused before any handshake is final over a list of addresses, as a handshake's failure is: the next
// address would present the same context. Taken for an address refused at once, the run went on to the next, whose own
// connect cleared the record -- an address refused at once after it (127.0.0.1:0, an AF_UNIX path nobody listens on)
// was told for the setup's refusal (EADDRNOTAVAIL, ENOENT), the setup's record gone (Huly QB-1284). The code told says
// which address ended the run: the last one's refusal where the run went on. The typed completion is told
// `setup_failed`, the one-argument form the marker.
TEST_F(TlsCloseNotify, ATlsSetupRefusedIsFinalOverAListOfAddresses) {
    namespace t        = tls_close_notify_l1_test;
    const auto context = t::a_context_that_is_not_ok();
    ASSERT_FALSE(context.ok()) << "the case proves nothing: the context is ok";
    ASSERT_EQ(listener.set_nonblocking(true), 0); // the backlog is drained after each row
    qb::io::tcp::listener second;                 // a second listening address, before one refused at once
    ASSERT_EQ(second.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    ASSERT_EQ(second.set_nonblocking(true), 0);
    const auto                                                          here    = qb::io::endpoint().as_in("127.0.0.1", port);
    const auto                                                          refused = qb::io::endpoint().as_in("127.0.0.1", 0);
    std::vector<std::pair<char const *, std::vector<qb::io::endpoint>>> rows{
        {"one address, listening", {here}},
        {"a listening address, then one refused at once (127.0.0.1:0)", {here, refused}},
        {"three addresses: listening, another listening, one refused at once",
         {here, qb::io::endpoint().as_in("127.0.0.1", second.local_endpoint().port()), refused}},
    };
    const qb::io::test::unix_socket_path nobody("tls-setup-final");
    rows.push_back({"a listening address, then an AF_UNIX path nobody listens on", {here, qb::io::endpoint().as_un(nobody.path.c_str())}});
    for (auto const &[what, addresses] : rows) {
        SCOPED_TRACE(what);
        bool            called = false;
        bool            open   = true;
        std::error_code code;
        std::error_code record;
        qb::io::async::tcp::connect(
            qb::io::tcp::ssl::socket{context}, addresses, std::string("localhost"),
            [&](qb::io::tcp::ssl::socket &&got, std::error_code const &told) {
                called = true;
                open   = got.is_open();
                code   = told;
                record = got.tls_failure();
            },
            60s, true);
        ASSERT_TRUE(pump_while_not([&] { return called; }, kWithinTheLinger)) << "the connector never completed";
        EXPECT_FALSE(open);
        EXPECT_EQ(code, std::error_code(qb::io::ssl::error::setup_failed)) << "told for the setup's refusal: " << code.message();
        EXPECT_EQ(record, qb::io::ssl::error::setup_failed) << "the setup's record is gone";
        Completion completion; // the one-argument form: the marker in the thread's error
        qb::io::async::tcp::connect(qb::io::tcp::ssl::socket{context}, addresses, std::string("localhost"), complete_into(completion), 60s,
                                    true);
        ASSERT_TRUE(pump_while_not([&] { return completion.called; }, kWithinTheLinger)) << "the connector never completed";
        EXPECT_EQ(completion.error, qb::io::ssl::failure_marker) << completion.text();
        EXPECT_EQ(completion.failure, qb::io::ssl::error::setup_failed) << completion.text();
        qb::io::tcp::socket raw;
        while (listener.accept(raw) == qb::io::SocketStatus::Done || second.accept(raw) == qb::io::SocketStatus::Done)
            raw.close();
    }
}

// A TLS setup refused on a connection its peer reset -- an upgrade (`init_client()`) asked after the reset came: the
// setup's teardown, `shutdown()`, answers there, and the marker is set after it: the thread's error tells the refused
// setup, never the teardown's answer (Huly QB-1284). The precondition is measured first, the marker already in the
// thread's error as one set before the teardown would be: a `shutdown()` that fails replaces it (ENOTCONN on POSIX after
// a reset), and one that succeeds clears it on Windows (Winsock sets 0 on every call that succeeds, and such a
// `shutdown()` succeeds there); where it is left alone -- a POSIX `shutdown()` that succeeds --, the order of the two
// cannot be told apart, and the case says so by name -- after what needs no premise: the setup's -1, and its record.
TEST_F(TlsCloseNotify, ATlsSetupRefusedOnAConnectionItsPeerResetIsToldTheMarkerNotTheTeardownsError) {
    namespace t        = tls_close_notify_l1_test;
    const auto context = t::a_context_that_is_not_ok();
    ASSERT_FALSE(context.ok()) << "the case proves nothing: the context is ok";
    std::string untellable; // why the order of the marker and the teardown cannot be told here, when it cannot
    for (const bool upgrade : {false, true}) {
        SCOPED_TRACE(upgrade ? "init_client() after the reset" : "a shutdown() after the reset, the precondition");
        qb::io::tcp::ssl::socket client{context};
        qb::io::tcp::socket      its_peer;
        ASSERT_EQ(static_cast<qb::io::tcp::socket &>(client).connect(qb::io::endpoint{"127.0.0.1", port}), 0);
        ASSERT_EQ(listener.accept(its_peer), qb::io::SocketStatus::Done);
        reset_connection(its_peer);
        std::this_thread::sleep_for(20ms); // the reset arrives
        if (!upgrade) {
            qb::io::socket::set_last_errno(qb::io::ssl::failure_marker); // as a marker set before the teardown would be
            const int shut   = ::shutdown(client.native_handle(), QB_SD_BOTH);
            const int answer = qb::io::socket::get_last_errno();
            client.close();
            if (answer == qb::io::ssl::failure_marker)
                untellable = "a shutdown() after the peer's reset leaves the thread's error alone here (it returned " + std::to_string(shut)
                             + "): a marker set before the teardown would survive it, nothing to tell apart";
            std::cout << "[  SETUP   ] a shutdown() after the peer's reset returned " << shut << ", the thread's error then " << spelled(answer)
                      << '\n';
            continue;
        }
        qb::io::socket::set_last_errno(0);
        const int ret   = client.init_client("localhost");
        const int error = qb::io::socket::get_last_errno();
        EXPECT_NE(ret, 0) << "the setup was not refused";
        EXPECT_EQ(client.tls_failure(), qb::io::ssl::error::setup_failed) << recorded(client);
        if (untellable.empty()) {
            EXPECT_EQ(error, qb::io::ssl::failure_marker) << "the teardown's answer told: " << spelled(error);
        }
        client.close();
    }
    if (!untellable.empty())
        GTEST_SKIP() << untellable; // after every assertion that needs no premise
}

// A setting OpenSSL refuses at the setup: an SNI name past its bound is OpenSSL's reason, recorded in "qb.ssl" as a
// handshake's is; an ALPN list qb cannot encode queues none: `ssl::error::setup_failed`, the message naming the setting.
TEST_F(TlsCloseNotify, ATlsSetupASettingRefusesIsRecordedWithItsReason) {
    ASSERT_EQ(listener.set_nonblocking(true), 0); // the backlog is drained below, then nothing waits
    {
        qb::io::tcp::ssl::socket client;
        client.set_insecure();
        qb::io::socket::set_last_errno(ECONNRESET);
        const int ret   = client.connect(qb::io::endpoint{"127.0.0.1", port}, std::string(300, 'a'));
        const int error = qb::io::socket::get_last_errno();
        EXPECT_EQ(ret, -1);
        EXPECT_EQ(error, qb::io::ssl::failure_marker) << spelled(error);
        EXPECT_EQ(&client.tls_failure().category(), &qb::io::ssl::openssl_category()) << recorded(client);
        std::cout << "[  SETUP   ] an SNI name of 300 octets: " << recorded(client) << '\n';
        client.close();
    }
    {
        qb::io::tcp::ssl::socket client;
        client.set_insecure();
        ASSERT_TRUE(client.set_alpn_protocols({std::string(300, 'p')})) << "the setting is applied at the setup";
        const int ret   = client.connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
        const int error = qb::io::socket::get_last_errno();
        EXPECT_EQ(ret, -1);
        EXPECT_EQ(error, qb::io::ssl::failure_marker) << spelled(error);
        EXPECT_EQ(client.tls_failure(), qb::io::ssl::error::setup_failed) << recorded(client);
        EXPECT_NE(client.tls_failure_message().find("pending setting"), std::string::npos) << recorded(client);
        client.close();
    }
    qb::io::tcp::socket raw;
    while (listener.accept(raw) == qb::io::SocketStatus::Done)
        raw.close();
}

// A setup OpenSSL refuses is told by its socket, as a handshake's failure is -- the SSL library's first entry of what
// the refusing call queued --, and leaves the queue as it found it: an SNI name past its bound, under a blocking and a
// non-blocking connect (Huly QB-1284, QB-1395). `get_last_ssl_error_string()`, by which a program of 3.3.0 read the
// reason after the -1, names it all the same. The case sets the queue itself, whatever the case before it left there:
// empty, then one entry of the program's, which alone stays.
TEST_F(TlsCloseNotify, ATlsSetupOpenSslRefusesTellsItsReasonAndLeavesTheQueueAsItWas) {
    ASSERT_EQ(listener.set_nonblocking(true), 0); // the backlog is drained after each row
    const std::string   name(300, 'a');           // past TLSEXT_MAXLEN_host_name (255): OpenSSL refuses it
    const unsigned long the_programs = ERR_PACK(ERR_LIB_USER, 0, 77);
    std::error_code     told_first;
    for (const int row : {0, 1, 2, 3}) {
        const bool blocking = row < 2, planted = row % 2 == 1;
        SCOPED_TRACE(std::string(blocking ? "connect()" : "n_connect()")
                     + (planted ? ", over an entry of the program's" : ", over an empty queue"));
        qb::io::tcp::ssl::socket client;
        client.set_insecure();
        const qb::io::endpoint here{"127.0.0.1", port};
        ERR_clear_error();
        if (planted)
            ERR_raise(ERR_LIB_USER, 77);
        const int ret = blocking ? client.connect(here, name) : client.n_connect(here, name);
        ASSERT_EQ(ret, -1);
        ASSERT_EQ(&client.tls_failure().category(), &qb::io::ssl::openssl_category()) << recorded(client);
        const auto                 told = static_cast<unsigned long>(static_cast<unsigned int>(client.tls_failure().value()));
        const std::string          said = client.get_last_ssl_error_string(); // read before the queue is, below
        std::vector<unsigned long> queue;
        for (unsigned long e = ERR_get_error(); e != 0; e = ERR_get_error())
            queue.push_back(e);
        EXPECT_EQ(queue, planted ? std::vector<unsigned long>{the_programs} : std::vector<unsigned long>{})
            << "the queue is not what the refused setup found";
        std::string read_back;
        for (const unsigned long e : queue)
            read_back += (read_back.empty() ? "" : " -> ") + std::to_string(ERR_GET_LIB(e)) + "/" + std::to_string(ERR_GET_REASON(e));
        std::cout << "[  SETUP   ] an SNI name of 300 octets, " << (blocking ? "connect()" : "n_connect()")
                  << (planted ? ", over an entry of the program's: " : ", over an empty queue: ") << recorded(client)
                  << "; the queue read back (lib/reason): " << (read_back.empty() ? "empty" : read_back) << "; get_last_ssl_error_string(): \""
                  << said << "\"\n";
        EXPECT_EQ(ERR_GET_LIB(told), ERR_LIB_SSL) << recorded(client);
        if (row == 0)
            told_first = client.tls_failure();
        EXPECT_EQ(client.tls_failure(), told_first) << recorded(client);
        const char *const reason = ERR_reason_error_string(told);
        ASSERT_NE(reason, nullptr) << recorded(client);
        EXPECT_NE(said.find(reason), std::string::npos) << "get_last_ssl_error_string() names another error than the one told";
        client.close();
        qb::io::tcp::socket raw;
        while (listener.accept(raw) == qb::io::SocketStatus::Done)
            raw.close();
    }
}

// Every -1 of the TLS socket's public calls with no failing call of its own tells a value of qb's, never what the thread
// held: no TLS session (ENOTCONN), no address to try (EADDRNOTAVAIL) -- an empty list, a name that resolved to none --,
// a family the socket does not connect (EAFNOSUPPORT).
TEST_F(TlsCloseNotify, EveryFailureOfTheTlsSocketWithNoFailingCallTellsAValueOfItsOwn) {
    char octet = 0;
    struct row {
        char const                                            *what;
        std::function<int(qb::io::tcp::ssl::socket &, char &)> call;
        int                                                    told;
    };
    const row rows[] = {
        {"handshake_status(), no session", [](qb::io::tcp::ssl::socket &s, char &) { return s.handshake_status(); }, ENOTCONN},
        {"connected(), no session", [](qb::io::tcp::ssl::socket &s, char &) { return s.connected(); }, ENOTCONN},
        {"read(), no session", [](qb::io::tcp::ssl::socket &s, char &o) { return s.read(&o, 1); }, ENOTCONN},
        {"write(), no session", [](qb::io::tcp::ssl::socket &s, char &o) { return s.write(&o, 1); }, ENOTCONN},
        {"connect(no endpoint)", [](qb::io::tcp::ssl::socket &s, char &) { return s.connect(std::vector<qb::io::endpoint>{}, "h"); },
         EADDRNOTAVAIL},
        {"connect(no endpoint, deadline)",
         [](qb::io::tcp::ssl::socket &s, char &) { return s.connect(std::vector<qb::io::endpoint>{}, "h", 1s); }, EADDRNOTAVAIL},
        {"connect(uri, an empty host)", [](qb::io::tcp::ssl::socket &s, char &) { return s.connect(qb::io::uri{"tcp://:443"}); },
         EADDRNOTAVAIL},
        {"connect(uri, an empty host, deadline)", [](qb::io::tcp::ssl::socket &s, char &) { return s.connect(qb::io::uri{"tcp://:443"}, 1s); },
         EADDRNOTAVAIL},
        {"n_connect(uri, an empty host)", [](qb::io::tcp::ssl::socket &s, char &) { return s.n_connect(qb::io::uri{"tcp://:443"}); },
         EADDRNOTAVAIL},
        // A URI with no authority keeps the family it was built with (`uri(text, af)`): one this socket does not connect.
        {"connect(uri, a family it does not connect)",
         [](qb::io::tcp::ssl::socket &s, char &) { return s.connect(qb::io::uri{"tcp:nowhere", AF_UNSPEC}); }, EAFNOSUPPORT},
        {"connect(uri, a family it does not connect, deadline)",
         [](qb::io::tcp::ssl::socket &s, char &) { return s.connect(qb::io::uri{"tcp:nowhere", AF_UNSPEC}, 1s); }, EAFNOSUPPORT},
        {"n_connect(uri, a family it does not connect)",
         [](qb::io::tcp::ssl::socket &s, char &) { return s.n_connect(qb::io::uri{"tcp:nowhere", AF_UNSPEC}); }, EAFNOSUPPORT},
    };
    for (auto const &[what, call, told] : rows) {
        for (const int before : std::initializer_list<int>{0, ECONNRESET}) {
            qb::io::tcp::ssl::socket fresh;
            qb::io::socket::set_last_errno(before);
            const int ret   = call(fresh, octet);
            const int error = qb::io::socket::get_last_errno();
            EXPECT_EQ(ret, -1) << what;
            EXPECT_EQ(error, told) << what << ", the thread's error before " << spelled(before) << ": told " << spelled(error);
        }
    }
}

// A TLS session whose descriptor is gone -- close() alone after its setup -- cannot be attached: handshake_status() and
// connected() tell the socket's "not a socket", EBADF on POSIX and WSAENOTSOCK on Windows (qb::io::socket_error_not_a_socket),
// whatever the thread held: Windows' slot read 9 as a Win32 error of its own (Huly QB-1284). The line printed says the
// value told, to be read on Windows.
TEST_F(TlsCloseNotify, ASessionWhoseDescriptorIsGoneIsToldTheSocketsNotASocketValue) {
    ASSERT_EQ(listener.set_nonblocking(true), 0); // the backlog is drained below
    for (const bool step : {true, false}) {
        for (const int before : std::initializer_list<int>{0, ECONNRESET}) {
            qb::io::tcp::ssl::socket client;
            client.set_insecure();
            const int started = client.n_connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
            ASSERT_TRUE(started == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno())) << "the connect did not start";
            ASSERT_NE(client.ssl_handle(), nullptr) << "the case proves nothing: no session was set up";
            client.close(); // the descriptor goes, the session stays
            qb::io::socket::set_last_errno(before);
            const int ret   = step ? client.handshake_status() : client.connected();
            const int error = qb::io::socket::get_last_errno();
            std::cout << "[  SOCKET  ] " << (step ? "handshake_status()" : "connected()") << " of a session whose descriptor is gone: " << ret
                      << ", the thread's error " << spelled(error) << " (the thread held " << spelled(before) << ")\n";
            EXPECT_EQ(ret, -1);
            EXPECT_EQ(error, qb::io::socket_error_not_a_socket) << spelled(error);
        }
    }
    qb::io::tcp::socket raw;
    while (listener.accept(raw) == qb::io::SocketStatus::Done)
        raw.close();
}

// A STARTTLS negotiation that answers `fail` is told its own failing call's error, else -- a refusal by decision --
// ECONNABORTED: the connector clears the thread's error before each step, so what an earlier
// call left -- ETIMEDOUT, EPIPE, another connection's read of a reset, a sleep -- is never read.
TEST_F(TlsCloseNotify, AStarttlsNegotiationThatFailsIsToldItsOwnCallsErrorElseARefusal) {
    namespace t = tls_close_notify_l1_test;
    ASSERT_EQ(listener.set_nonblocking(true), 0);
    const qb::io::uri remote{"tcp://127.0.0.1:" + std::to_string(port)};
    enum class plant { none, timedout, pipe, another_connections_reset, a_sleep };
    for (const plant planted : {plant::none, plant::timedout, plant::pipe, plant::another_connections_reset, plant::a_sleep}) {
        SCOPED_TRACE("a decision to fail, after " + std::to_string(static_cast<int>(planted)));
        Completion completion;
        qb::io::async::tcp::starttls_connect<qb::io::tcp::ssl::socket, declining_negotiator>(remote, complete_into(completion), 60s, false);
        std::this_thread::sleep_for(20ms);
        qb::io::tcp::socket its_peer, other, others_peer;
        ASSERT_TRUE(takes_the_next(listener, its_peer));
        int left = 0;
        switch (planted) {
            case plant::none:
                break;
            case plant::timedout:
                left = ETIMEDOUT;
                break;
            case plant::pipe:
                left = EPIPE;
                break;
            case plant::another_connections_reset: {
                ASSERT_EQ(other.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
                std::this_thread::sleep_for(20ms);
                ASSERT_TRUE(takes_the_next(listener, others_peer));
                reset_connection(others_peer);
                std::this_thread::sleep_for(20ms);
                char octet = 0;
                ASSERT_EQ(other.read(&octet, 1), -1);
                left = qb::io::socket::get_last_errno();
                ASSERT_EQ(left, ECONNRESET) << "the plant: another connection's read of a reset";
                break;
            }
            case plant::a_sleep:
                std::this_thread::sleep_for(2ms); // macOS: a nanosleep() that succeeds leaves ETIMEDOUT
                left = qb::io::socket::get_last_errno();
                break;
        }
        if (planted == plant::timedout || planted == plant::pipe)
            qb::io::socket::set_last_errno(left);
        ASSERT_TRUE(pump_while_not([&] { return completion.called; }, kWithinTheLinger)) << "the connector never completed";
        EXPECT_EQ(completion.error, ECONNABORTED)
            << "a refusal by decision, the thread having held " << spelled(left) << ": " << completion.text();
        EXPECT_FALSE(completion.open);
        other.close();
        its_peer.close();
    }
    struct own_call {
        char const                                *what;
        std::function<void(Completion &)>          connect;
        std::function<void(qb::io::tcp::socket &)> peer;
        int                                        expected; ///< what the connect is told; -1: what the negotiator's call left
    };
    const own_call rows[] = {
        {"its read reset by the peer",
         [&](Completion &c) {
             qb::io::async::tcp::starttls_connect<qb::io::tcp::ssl::socket, t::reading_negotiator>(remote, complete_into(c), 60s, false);
         },
         [](qb::io::tcp::socket &peer) { reset_connection(peer); }, ECONNRESET},
        {"the peer's end of stream inside the negotiation",
         [&](Completion &c) {
             qb::io::async::tcp::starttls_connect<qb::io::tcp::ssl::socket, t::reading_negotiator>(remote, complete_into(c), 60s, false);
         },
         [](qb::io::tcp::socket &peer) { static_cast<void>(::shutdown(peer.native_handle(), QB_SD_SEND)); }, ECONNABORTED},
        {"its write on a direction it shut",
         [&](Completion &c) {
             qb::io::async::tcp::starttls_connect<qb::io::tcp::ssl::socket, t::shut_writer_negotiator>(remote, complete_into(c), 60s, false);
         },
         [](qb::io::tcp::socket &) {}, -1},
        {"a would-block it gives up on",
         [&](Completion &c) {
             qb::io::async::tcp::starttls_connect<qb::io::tcp::ssl::socket, t::impatient_negotiator>(remote, complete_into(c), 60s, false);
         },
         [](qb::io::tcp::socket &) {}, ECONNABORTED},
    };
    for (auto const &r : rows) {
        SCOPED_TRACE(r.what);
        t::g_left_by_its_call = -1;
        Completion completion;
        r.connect(completion);
        std::this_thread::sleep_for(20ms);
        qb::io::tcp::socket its_peer;
        ASSERT_TRUE(takes_the_next(listener, its_peer));
        r.peer(its_peer);
        ASSERT_TRUE(pump_while_not([&] { return completion.called; }, kWithinTheLinger)) << "the connector never completed";
        const int expected = r.expected == -1 ? t::g_left_by_its_call : r.expected;
        std::cout << "[STARTTLS  ] " << r.what << ": its call left " << spelled(t::g_left_by_its_call) << "; told " << completion.text()
                  << '\n';
        EXPECT_EQ(completion.error, expected) << completion.text();
        if (r.expected == -1) {
            EXPECT_NE(expected, 0) << "the case proves nothing: the negotiator's write did not fail";
#if !defined(_WIN32)
            EXPECT_EQ(expected, EPIPE) << spelled(expected);
#endif
        }
        its_peer.close();
    }
}

#ifdef QB_WITH_LOGGING // what its case alone uses
namespace tls_close_notify_log_test {

/// A child's stderr holds `expected`: read as a substring, never a regular expression (Windows' GoogleTest has its
/// "simple" ones only).
class says : public ::testing::MatcherInterface<const std::string &> {
public:
    explicit says(std::string expected)
        : _expected(std::move(expected)) {}
    bool
    MatchAndExplain(const std::string &err, ::testing::MatchResultListener *) const override {
        return err.find(_expected) != std::string::npos;
    }
    void
    DescribeTo(std::ostream *os) const override {
        *os << "holds \"" << _expected << "\"";
    }

private:
    std::string _expected;
};

/// In a child of the case: the process's logger re-opened on a file of the child's own at the debug level, three
/// connections a listener given no context refuses, the writer joined by a re-open, the file read. Its line says the
/// counts; it exits 0 for one critical line naming the misconfiguration and two debug lines, else 1.
[[noreturn]] void
count_the_refusals_logged() {
    const auto      dir = std::filesystem::temp_directory_path() / ("qb-tls-refusals-" + std::to_string(::getpid()));
    std::error_code ignored;
    std::filesystem::create_directories(dir, ignored);
    qb::io::log::init((dir / "refusals").string(), 1);
    qb::io::log::setLevel(qb::io::log::Level::DEBUG);
    {
        qb::io::tcp::ssl::listener server; // no context: every session is refused
        if (server.listen_v4(0, "127.0.0.1") != qb::io::SocketStatus::Done)
            std::_Exit(3);
        const auto at = server.local_endpoint().port();
        for (int i = 0; i < 3; ++i) {
            qb::io::tcp::socket peer;
            if (peer.connect_v4("127.0.0.1", at) != qb::io::SocketStatus::Done)
                std::_Exit(3);
            if (i % 2 == 0) {
                if (server.accept().is_open())
                    std::_Exit(4);
            } else {
                qb::io::tcp::ssl::socket accepted;
                if (server.accept(accepted) != -1)
                    std::_Exit(4);
            }
            peer.close();
        }
    }
    qb::io::log::init((dir / "after").string(), 1); // the writer joined: every line queued is in refusals.1.log
    std::ifstream file(dir / "refusals.1.log");
    std::string   line;
    int           critical = 0, debug = 0;
    bool          named = true;
    while (std::getline(file, line)) {
        if (line.find("[CRIT]") != std::string::npos && line.find("TLS listener") != std::string::npos) {
            ++critical;
            named = named && line.find("it was given no TLS context") != std::string::npos;
        }
        if (line.find("[DEBUG]") != std::string::npos && line.find("the session of an accepted connection was refused") != std::string::npos)
            ++debug;
    }
    file.close();
    std::filesystem::remove_all(dir, ignored);
    std::fprintf(stderr, "[  LOG     ] three refused connections: %d critical line(s)%s, %d debug line(s)\n", critical,
                 named ? "" : " (one names no misconfiguration)", debug);
    std::fflush(stderr);
    std::_Exit(critical == 1 && named && debug == 2 ? 0 : 1);
}

} // namespace tls_close_notify_log_test
#endif

// A listener given no context refuses every connection it accepts, and a peer opens them at will: its misconfiguration
// is one critical line, at its first refusal; every later refusal is a debug line -- one critical line per connection
// was a line a peer could write at will (Huly QB-1284). Read from the log file itself, the writer joined first -- in a
// child: the logger, its file's descriptor and its level are the process's, and a case that re-opened them here would
// leave every later case of this binary on another descriptor than the one it found.
// The listener's mark is a plain member: the class stays move-only, as its declarations make it (Huly QB-1284).
static_assert(!std::is_copy_constructible_v<qb::io::tcp::ssl::listener> && !std::is_copy_assignable_v<qb::io::tcp::ssl::listener>
              && std::is_move_constructible_v<qb::io::tcp::ssl::listener> && std::is_move_assignable_v<qb::io::tcp::ssl::listener>);
TEST_F(TlsCloseNotify, AListenerGivenNoContextLogsItsMisconfigurationOnceAtTheCriticalLevel) {
#ifndef QB_WITH_LOGGING
    GTEST_SKIP() << "a build without logging writes no line";
#else
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    EXPECT_EXIT(tls_close_notify_log_test::count_the_refusals_logged(), ::testing::ExitedWithCode(0),
                ::testing::MakeMatcher(new tls_close_notify_log_test::says("1 critical line(s), 2 debug line(s)")));
#endif
}

// The server's side: an accepted connection whose TLS session is refused --
// here a listener with no context, so `SSL_new()` refuses -- is aborted: the accepted descriptor closed (its peer reads
// the end), ECONNABORTED told as a value after the close whatever the thread held, OpenSSL's queue left as the thread
// had it -- empty when it was, an entry of the program's and nothing else when it held one: the case sets the queue
// itself, whatever the case before it left there --, and the listener goes on -- its next connection, the context in
// place, is served. Both forms of `accept()`.
TEST_F(TlsCloseNotify, AnAcceptedConnectionWhoseTlsSessionIsRefusedIsAbortedAndTheListenerGoesOn) {
    qb::io::tcp::ssl::listener server; // no context: every session is refused
    ASSERT_EQ(server.listen_v4(0, "127.0.0.1"), 0);
    const auto          server_port   = server.local_endpoint().port();
    const unsigned long the_programs  = ERR_PACK(ERR_LIB_USER, 0, 77);
    int                 the_iteration = 0;
    for (const bool socket_form : {false, true}) {
        for (const int before : {ETIMEDOUT, ECONNRESET, ETIMEDOUT, ECONNRESET}) {
            const bool planted = the_iteration++ % 4 >= 2; // each form: an empty queue twice, then the program's entry twice
            SCOPED_TRACE(std::string(socket_form ? "accept()" : "accept(ssock)") + ", the thread's error before " + spelled(before)
                         + (planted ? ", over an entry of the program's" : ", over an empty queue"));
            qb::io::tcp::socket client;
            ASSERT_EQ(client.connect_v4("127.0.0.1", server_port), qb::io::SocketStatus::Done);
            ERR_clear_error();
            if (planted)
                ERR_raise(ERR_LIB_USER, 77);
            qb::io::socket::set_last_errno(before);
            int  ret = 0, error = 0;
            bool open = true;
            if (socket_form) {
                auto accepted = server.accept();
                error         = qb::io::socket::get_last_errno();
                open          = accepted.is_open();
            } else {
                qb::io::tcp::ssl::socket accepted;
                ret   = server.accept(accepted); // -1, what 3.3.0 returned for a refused session; the value is the slot's
                error = qb::io::socket::get_last_errno();
                open  = accepted.is_open();
                EXPECT_EQ(ret, -1) << "accept(ssock) returns what 3.3.0 returned for a refused session";
            }
            EXPECT_EQ(error, ECONNABORTED) << "told " << spelled(error);
            EXPECT_FALSE(open);
            if (planted) {
                EXPECT_EQ(ERR_get_error(), the_programs) << "the program's entry is gone, or OpenSSL's reason stands before it";
            }
            EXPECT_EQ(ERR_peek_error(), 0ul) << "OpenSSL's reason left queued for the next connection's failure";
            ERR_clear_error();
            ASSERT_EQ(client.set_nonblocking(false), 0);
            char octet = 0;
            EXPECT_EQ(client.read(&octet, 1), -1) << "the peer did not read the end";
            client.close();
        }
    }
    ASSERT_TRUE(server.reload_context(
        qb::io::ssl::Context::server(qb::io::test::ssl_resource_path("cert.pem"), qb::io::test::ssl_resource_path("key.pem"))));
    qb::io::tcp::ssl::socket served;
    int                      client_ret = -2;
    std::atomic<bool>        server_done{false};
    std::thread              client_side([&] {
        qb::io::tcp::ssl::socket client;
        client.set_insecure();
        client_ret = client.connect(qb::io::endpoint{"127.0.0.1", server_port}, "localhost");
        if (client_ret == 0) {
            // Kept until the server has its handshake's end: a client gone at once leaves the server's TLS 1.3 tickets
            // to a closed peer, which Windows answers with a reset -- the server's handshake fails, not the listener.
            for (int waited = 0; !server_done.load() && waited < 5000; ++waited)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            client.close();
        }
    });
    ASSERT_EQ(server.accept(served), 0) << "the listener stopped accepting";
    // The served side's handshake, stepped until it ends -- bounded: a client that never answers is a failure with
    // words, not the entry's timeout.
    int        step     = 0;
    const auto deadline = steady::now() + kWithinTheLinger;
    while ((step = served.handshake_status()) == 0 && steady::now() < deadline)
        std::this_thread::sleep_for(1ms);
    if (step == 0)
        ADD_FAILURE() << "the served connection's handshake did not end in 5 s: the client never answered";
    server_done = true;
    client_side.join();
    EXPECT_EQ(step, 1) << "the next connection was not served";
    EXPECT_EQ(client_ret, 0);
    served.close();
    server.close();
}

// The connect's own error, typed. A completion that takes
// `(Socket &&, std::error_code const &)` is handed EXACTLY what a coroutine awaiter's `error()` answers for the same
// failure -- one function composes both --, empty for a connected socket; a name the resolver refuses is the resolver's
// answer, typed, where the thread's error can only say EADDRNOTAVAIL.
namespace tls_close_notify_l10_test {

/// Accepted at namespace scope -- instantiated, never called: each shape of completion compiles, the typed one too.
[[maybe_unused]] void
the_one_argument_completion_compiles() {
    qb::io::async::tcp::connect<qb::io::tcp::ssl::socket>(qb::io::uri{"tcp://127.0.0.1:1"}, [](qb::io::tcp::ssl::socket &&) {});
}
[[maybe_unused]] void
the_typed_completion_compiles() {
    qb::io::async::tcp::connect<qb::io::tcp::ssl::socket>(qb::io::uri{"tcp://127.0.0.1:1"},
                                                          [](qb::io::tcp::ssl::socket &&, std::error_code const &) {});
    qb::io::async::tcp::starttls_connect<qb::io::tcp::ssl::socket, tls_close_notify_test::declining_negotiator>(
        qb::io::uri{"tcp://127.0.0.1:1"}, [](qb::io::tcp::ssl::socket &&, std::error_code const &) {});
}

/// A name the resolver refuses without a query: a label of 70 octets, past RFC 1035's 63 (measured on macOS: 0.13 ms
/// and EAI_NONAME, where a name sent to the resolver takes 60 to 135 ms).
std::string
a_name_the_resolver_refuses() {
    return std::string(70, 'b') + ".com";
}

/// The system's resolver keeps a descriptor of its own from its first use (macOS: its connection to mDNSResponder). Its
/// first use is made here, at the binary's start, before any case's census: the descriptor is the process's at every
/// start, and a census at a case's end reads what the case left -- whichever census the fixture keeps.
const bool resolver_used_once = [] {
    static_cast<void>(qb::io::tcp::resolve_endpoints(AF_INET, a_name_the_resolver_refuses(), 443));
    return true;
}();

struct typed_seen {
    bool            called = false;
    bool            open   = false;
    std::error_code code;
};
struct awaited_seen {
    bool            done    = false;
    bool            engaged = false;
    std::error_code error;
    std::string     message;
};

auto
typed_into(typed_seen &seen) {
    return [&seen](qb::io::tcp::ssl::socket &&socket, std::error_code const &code) {
        seen.called = true;
        seen.open   = socket.is_open();
        seen.code   = code;
        if (socket.is_open())
            socket.close();
    };
}

} // namespace tls_close_notify_l10_test

TEST_F(TlsCloseNotify, ATypedCompletionIsToldWhatTheAwaiterTellsForEveryFailure) {
    namespace t = tls_close_notify_l10_test;
    const qb::io::test::coroutine_scope_cleanup cleanup;
    ASSERT_EQ(listener.set_nonblocking(true), 0);
    const auto                          bad_context = tls_close_notify_l1_test::a_context_that_is_not_ok();
    const qb::io::uri                   here{"tcp://127.0.0.1:" + std::to_string(port)};
    const qb::io::uri                   unresolved{"tcp://" + t::a_name_the_resolver_refuses() + ":443"};
    const std::vector<qb::io::endpoint> to_here{qb::io::endpoint{"127.0.0.1", port}};
    const std::vector<qb::io::endpoint> to_refused{qb::io::endpoint{"127.0.0.1", 1}};
    enum class serve { nothing, the_backlog, a_refused_certificate };
    struct row {
        char const                                                 *what;
        serve                                                       peer;
        std::function<void(t::typed_seen &)>                        typed;
        std::function<qb::io::async::task<void>(t::awaited_seen &)> awaited;
    };
    using stcp       = qb::io::transport::stcp;
    using tls        = qb::io::tcp::ssl::socket;
    const row rows[] = {
        {"a refused connect", serve::nothing,
         [&](t::typed_seen &s) { qb::io::async::tcp::connect<tls>(to_refused, "localhost", t::typed_into(s), 60s, false); },
         [&](t::awaited_seen &s) -> qb::io::async::task<void> {
             auto op   = qb::io::async::tcp::connect<stcp>(to_refused, "localhost", 60s, false);
             auto so   = co_await op;
             s.engaged = so.has_value(), s.error = op.error(), s.message = op.message(), s.done = true;
         }},
        {"no address to try", serve::nothing,
         [&](t::typed_seen &s) {
             qb::io::async::tcp::connect<tls>(std::vector<qb::io::endpoint>{}, "localhost", t::typed_into(s), 60s, false);
         },
         [&](t::awaited_seen &s) -> qb::io::async::task<void> {
             auto op   = qb::io::async::tcp::connect<stcp>(std::vector<qb::io::endpoint>{}, "localhost", 60s, false);
             auto so   = co_await op;
             s.engaged = so.has_value(), s.error = op.error(), s.message = op.message(), s.done = true;
         }},
        {"a name the resolver refuses", serve::nothing,
         [&](t::typed_seen &s) { qb::io::async::tcp::connect<tls>(unresolved, t::typed_into(s), 60s, false); },
         [&](t::awaited_seen &s) -> qb::io::async::task<void> {
             auto op   = qb::io::async::tcp::connect<stcp>(unresolved, 60s, false);
             auto so   = co_await op;
             s.engaged = so.has_value(), s.error = op.error(), s.message = op.message(), s.done = true;
         }},
        {"a certificate refused", serve::a_refused_certificate,
         [&](t::typed_seen &s) { qb::io::async::tcp::connect<tls>(to_here, "localhost", t::typed_into(s), 60s, true); },
         [&](t::awaited_seen &s) -> qb::io::async::task<void> {
             auto op   = qb::io::async::tcp::connect<stcp>(to_here, "localhost", 60s, true);
             auto so   = co_await op;
             s.engaged = so.has_value(), s.error = op.error(), s.message = op.message(), s.done = true;
         }},
        {"a context that is not ok", serve::the_backlog,
         [&](t::typed_seen &s) { qb::io::async::tcp::connect(tls{bad_context}, here, t::typed_into(s), 60s, true); },
         [&](t::awaited_seen &s) -> qb::io::async::task<void> {
             auto op   = qb::io::async::tcp::connect_with_socket<stcp>(tls{bad_context}, here, 60s);
             auto so   = co_await op;
             s.engaged = so.has_value(), s.error = op.error(), s.message = op.message(), s.done = true;
         }},
        {"a deadline", serve::the_backlog,
         [&](t::typed_seen &s) { qb::io::async::tcp::connect<tls>(to_here, "localhost", t::typed_into(s), 300ms, false); },
         [&](t::awaited_seen &s) -> qb::io::async::task<void> {
             auto op   = qb::io::async::tcp::connect<stcp>(to_here, "localhost", 300ms, false);
             auto so   = co_await op;
             s.engaged = so.has_value(), s.error = op.error(), s.message = op.message(), s.done = true;
         }},
        {"a STARTTLS refusal by decision", serve::the_backlog,
         [&](t::typed_seen &s) {
             qb::io::async::tcp::starttls_connect<tls, tls_close_notify_test::declining_negotiator>(here, t::typed_into(s), 60s, false);
         },
         [&](t::awaited_seen &s) -> qb::io::async::task<void> {
             auto op   = qb::io::async::tcp::starttls_connect<stcp, tls_close_notify_test::declining_negotiator>(here, 60s, false);
             auto so   = co_await op;
             s.engaged = so.has_value(), s.error = op.error(), s.message = op.message(), s.done = true;
         }},
    };
    auto drain = [&] {
        qb::io::tcp::socket raw;
        while (listener.accept(raw) == qb::io::SocketStatus::Done)
            raw.close();
    };
    for (auto const &r : rows) {
        SCOPED_TRACE(r.what);
        t::typed_seen   typed;
        t::awaited_seen awaited;
        for (const bool by_awaiter : {false, true}) {
            if (by_awaiter)
                qb::io::async::coro_scheduler().spawn([&]() -> qb::io::async::task<void> { co_await r.awaited(awaited); });
            else
                r.typed(typed);
            auto finished = [&] {
                return by_awaiter ? awaited.done : typed.called;
            };
            if (r.peer == serve::a_refused_certificate) {
                RawContext context{RawContext::role::server};
                RawPeer    peer{context, RawContext::role::server};
                ASSERT_NO_FATAL_FAILURE(serve_the_handshake(listener, peer, finished));
            } else {
                ASSERT_TRUE(pump_while_not(finished, kWithinTheLinger))
                    << (by_awaiter ? "the awaiter" : "the typed completion") << " never completed";
            }
            drain();
        }
        std::cout << "[  TYPED   ] " << r.what << ": the completion " << typed.code.category().name() << " " << typed.code.value() << " \""
                  << typed.code.message() << "\"; the awaiter " << awaited.error.category().name() << " " << awaited.error.value() << " \""
                  << awaited.message << "\"\n";
        EXPECT_FALSE(typed.open);
        EXPECT_FALSE(awaited.engaged);
        EXPECT_TRUE(typed.code) << "a failure handed no error";
        EXPECT_EQ(typed.code, awaited.error) << "the completion and the awaiter told two errors for one failure";
        if (std::string(r.what) == "a name the resolver refuses") {
            EXPECT_NE(typed.code, std::errc::address_not_available);
#if defined(_WIN32)
            // The resolver's answer is a system code there (resolve_endpoints()): told as every system code is, the
            // awaiter's message empty, its sentence the code's own.
            EXPECT_EQ(&typed.code.category(), &std::system_category()) << typed.code.category().name();
            EXPECT_EQ(awaited.message, "") << "a system code with a message of its own";
#else
            EXPECT_EQ(&typed.code.category(), &qb::io::resolver_category()) << typed.code.category().name();
            EXPECT_EQ(awaited.message, typed.code.message()) << "the awaiter's message is not the resolver's sentence";
#endif
        }
    }
}

/// @test The awaited connect on a socket of the caller's verifies the server unless its last argument says not to, as the
///       callback form does: the certificate served here is no authority's.
TEST_F(TlsCloseNotify, AnAwaitedConnectOnTheCallersSocketVerifiesThePeerUnlessToldNotTo) {
    using stcp = qb::io::transport::stcp;
    using tls  = qb::io::tcp::ssl::socket;
    const qb::io::test::coroutine_scope_cleanup cleanup;
    ASSERT_EQ(listener.set_nonblocking(true), 0);
    const qb::io::uri here{"tcp://127.0.0.1:" + std::to_string(port)};
    enum class asked { nothing, to_verify, not_to };
    for (const asked how : {asked::nothing, asked::to_verify, asked::not_to}) {
        SCOPED_TRACE(static_cast<int>(how));
        tls_close_notify_l10_test::awaited_seen seen;
        qb::io::async::coro_scheduler().spawn([&]() -> qb::io::async::task<void> {
            // One return for each call: Visual Studio 2022 moves what `a ? f() : g()` gives, and an awaiter does not move.
            const auto dial = [&] {
                if (how == asked::nothing)
                    return qb::io::async::tcp::connect_with_socket<stcp>(tls{}, here, 3s);
                return qb::io::async::tcp::connect_with_socket<stcp>(tls{}, here, 3s, how == asked::to_verify);
            };
            auto op      = dial();
            auto socket  = co_await op;
            seen.engaged = socket.has_value(), seen.error = op.error(), seen.message = op.message(), seen.done = true;
        });
        RawContext context{RawContext::role::server};
        RawPeer    peer{context, RawContext::role::server};
        ASSERT_NO_FATAL_FAILURE(serve_the_handshake(listener, peer, [&] { return seen.done; }));
        EXPECT_EQ(seen.engaged, how == asked::not_to) << seen.message;
        EXPECT_EQ(static_cast<bool>(seen.error), how != asked::not_to) << seen.error.message();
    }
}

// A name the resolver refuses, through the one-argument completion: the thread's error is EADDRNOTAVAIL on POSIX -- an
// EAI_* code cannot travel in errno; 3.3.0 told no value of its own there (read at its tag) --; a typed completion is handed
// the resolver's own. A generic
// lambda, which accepts both shapes, is handed the typed one. A connect that succeeds hands an empty code. The
// three-argument resolve_endpoints() is unchanged and drops what the four-argument one keeps.
TEST_F(TlsCloseNotify, TheResolversAnswerIsTypedAndTheOneArgumentFormIsUnchanged) {
    namespace t = tls_close_notify_l10_test;
    const qb::io::uri unresolved{"tcp://" + t::a_name_the_resolver_refuses() + ":443"};
    {
        bool called = false;
        int  error  = -1;
        qb::io::async::tcp::connect<qb::io::tcp::ssl::socket>(
            unresolved,
            [&](qb::io::tcp::ssl::socket &&) {
                called = true;
                error  = qb::io::socket::get_last_errno();
            },
            60s, false);
        ASSERT_TRUE(pump_while_not([&] { return called; }, kWithinTheLinger));
#if !defined(_WIN32)
        EXPECT_EQ(error, EADDRNOTAVAIL) << spelled(error);
#endif
    }
    {
        std::size_t shape = 0;
        qb::io::async::tcp::connect<qb::io::tcp::ssl::socket>(
            unresolved, [&](auto &&, auto const &...code) { shape = 1 + sizeof...(code); }, 60s, false);
        ASSERT_TRUE(pump_while_not([&] { return shape != 0; }, kWithinTheLinger));
        EXPECT_EQ(shape, 2u) << "a callable that accepts both shapes was not handed the error";
    }
    {
        bool            called = false, open = false;
        std::error_code code = std::make_error_code(std::errc::io_error);
        qb::io::async::tcp::connect<qb::io::tcp::socket>(qb::io::uri{"tcp://127.0.0.1:" + std::to_string(port)},
                                                         [&](qb::io::tcp::socket &&socket, std::error_code const &ec) {
                                                             called = true;
                                                             open   = socket.is_open();
                                                             code   = ec;
                                                             socket.close();
                                                         });
        ASSERT_TRUE(pump_while_not([&] { return called; }, kWithinTheLinger));
        EXPECT_TRUE(open);
        EXPECT_FALSE(code) << "a connect that succeeded handed " << code.message();
        qb::io::tcp::socket raw;
        static_cast<void>(listener.accept(raw));
        raw.close();
    }
    std::error_code ec    = std::make_error_code(std::errc::io_error);
    const auto      four  = qb::io::tcp::resolve_endpoints(AF_INET, "127.0.0.1", 443, ec);
    const auto      three = qb::io::tcp::resolve_endpoints(AF_INET, "127.0.0.1", 443);
    EXPECT_FALSE(ec);
    ASSERT_EQ(four.size(), three.size());
    ASSERT_FALSE(three.empty());
    const auto none = qb::io::tcp::resolve_endpoints(AF_INET, t::a_name_the_resolver_refuses(), 443, ec);
    EXPECT_TRUE(none.empty());
    EXPECT_TRUE(qb::io::tcp::resolve_endpoints(AF_INET, t::a_name_the_resolver_refuses(), 443).empty());
#if !defined(_WIN32)
    EXPECT_EQ(&ec.category(), &qb::io::resolver_category()) << ec.category().name();
    EXPECT_EQ(ec.value(), EAI_NONAME);
    EXPECT_EQ(ec.message(), ::gai_strerror(EAI_NONAME));
    EXPECT_STREQ(qb::io::resolver_category().name(), "qb.resolver");
#endif
}

// A BLOCKING connect whose handshake meets a socket error handCheck() keeps for a
// step made again (ENOBUFS) makes no step again: its -1 is final, and it tells the error of the call that failed --
// never the would-block handCheck() answers the io layer. The error is set again over the close, which FAILS on POSIX
// once the peer has reset the connection (ENOTCONN): a POSIX row tells the two lines from their absence. The plant goes
// through OpenSSL's info callback, on a context of the test's: at the handshake's start the peer resets, and the first
// write fails ENOBUFS.
namespace tls_close_notify_l4_test {

struct blocking_plant {
    qb::io::tcp::listener *listener = nullptr;
    qb::io::tcp::socket    accepted;
    bool                   planted = false;
};
inline blocking_plant *g_plant = nullptr;

void
plant_at_the_handshakes_start(const SSL *ssl, int where, int) {
    if (!(where & SSL_CB_HANDSHAKE_START) || g_plant == nullptr || g_plant->planted)
        return;
    g_plant->planted = true;
    if (g_plant->listener->accept(g_plant->accepted) == qb::io::SocketStatus::Done)
        tls_close_notify_test::reset_connection(g_plant->accepted);
    std::this_thread::sleep_for(50ms); // the reset arrives
    tls_close_notify_test::inject_once::install(const_cast<SSL *>(ssl), true);
    tls_close_notify_test::inject_once::fail_write = ENOBUFS;
}

} // namespace tls_close_notify_l4_test

TEST_F(TlsCloseNotify, ABlockingConnectWhoseHandshakeMeetsAKeptErrorTellsThatError) {
    namespace t  = tls_close_notify_l4_test;
    auto context = qb::io::ssl::Context::client();
    ASSERT_TRUE(context.ok()) << context.error();
    SSL_CTX_set_info_callback(context.native(), t::plant_at_the_handshakes_start);
    t::blocking_plant planted;
    planted.listener = &listener;
    t::g_plant       = &planted;
    qb::io::tcp::ssl::socket client{context};
    client.set_insecure();
    qb::io::socket::set_last_errno(0);
    const int ret   = client.connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
    const int error = qb::io::socket::get_last_errno();
    t::g_plant      = nullptr;
    std::cout << "[ BLOCKING ] ENOBUFS in its handshake, the peer's reset before the close: " << ret << ", the thread's error "
              << spelled(error) << ", " << recorded(client) << '\n';
    ASSERT_TRUE(planted.planted) << "the case proves nothing: the info callback never ran";
    EXPECT_EQ(ret, -1);
    EXPECT_EQ(error, ENOBUFS) << "not the error of the call that failed: " << spelled(error);
    client.close();
    planted.accepted.close();
}

// The same refusal met by qb's secure acceptor (transport::saccept): `accept(ssock)` returns -1 as in 3.3.0 and tells
// ECONNABORTED in the thread's error; the acceptor reads that slot right after the call and goes on with the next
// connection -- an acceptor that took the -1 for its own end would stop serving the port (the
// return kept after CI read a change of it).
TEST_F(TlsCloseNotify, ASessionTheListenerRefusesLeavesTheSecureAcceptorServing) {
    server = std::make_unique<TlsServer>(); // no context: SSL_new() refuses every session
    ASSERT_EQ(server->transport().listen_v4(0, "127.0.0.1"), 0);
    server_port = server->transport().local_endpoint().port();
    server->start();
    qb::io::tcp::socket refused;
    ASSERT_EQ(refused.connect_v4("127.0.0.1", server_port), qb::io::SocketStatus::Done);
    ASSERT_EQ(refused.set_nonblocking(true), 0);
    char       octet = 0;
    const auto end   = steady::now() + kWithinTheLinger;
    bool       ended = false;
    while (!ended && steady::now() < end) {
        qb::io::async::run(EVRUN_NOWAIT);
        const int got = refused.read(&octet, 1);
        ended         = got == 0 || (got < 0 && !qb::io::socket::not_recv_error(qb::io::socket::get_last_errno()));
        if (!ended)
            std::this_thread::sleep_for(1ms);
    }
    ASSERT_TRUE(ended) << "the refused connection was never closed by the acceptor";
    refused.close();
    ERR_clear_error();
    ASSERT_TRUE(server->transport().reload_context(
        qb::io::ssl::Context::server(qb::io::test::ssl_resource_path("cert.pem"), qb::io::test::ssl_resource_path("key.pem"))));
    g_state->handle = qb::io::invalid_socket;
    qb::io::tcp::socket served;
    ASSERT_EQ(served.connect_v4("127.0.0.1", server_port), qb::io::SocketStatus::Done);
    const auto until = steady::now() + kWithinTheLinger;
    while (g_state->handle == qb::io::invalid_socket && steady::now() < until) {
        qb::io::async::run(EVRUN_NOWAIT);
        std::this_thread::sleep_for(1ms);
    }
    EXPECT_NE(g_state->handle, qb::io::invalid_socket) << "the secure acceptor stopped serving after the refused session";
    served.close();
    server.reset();
    qb::io::async::run(EVRUN_NOWAIT);
}

// A client that leaves right after its handshake -- its close_notify, then its
// descriptor closed, the session's tickets unread (TLS 1.3) or its Finished just read (TLS 1.2) -- is a clean end to
// the session: no error told. Twenty times a version (measured: 20 of 20 clean on OpenSSL 4.1.0 and 3.5.9). On
// Windows a session that writes its tickets to a client already gone may be told a reset before it reads the
// close_notify: there the case PRINTS what each end told and asserts nothing of it, and the row is decided from that.
TEST_F(TlsCloseNotify, AClientThatLeavesRightAfterItsHandshakeIsACleanEndToTheSession) {
    std::map<std::string, int> ends;
    for (int i = 0; i < 20; ++i) {
        for (const int max_version : {0, TLS1_2_VERSION}) {
            state = State{};
            RawContext context{RawContext::role::client, max_version};
            RawPeer    peer{context, RawContext::role::client};
            ASSERT_NO_FATAL_FAILURE(connect_to_server(peer));
            static_cast<void>(peer.close_notify());
            peer.tcp.close();
            ASSERT_TRUE(pump_while_not([&] { return state.disconnected == 1; }, kWithinTheLinger)) << "the session was never told";
            const std::string what = std::string(max_version ? "TLS 1.2: " : "TLS 1.3: ") + "reason " + std::to_string(state.told_reason) + ", "
                                     + state.told_code.category().name() + " " + std::to_string(state.told_code.value()) + " \""
                                     + state.told_message + "\"";
            ++ends[what];
#ifndef _WIN32
            EXPECT_FALSE(state.told_code) << "a client that left cleanly was told to the session as a failure: " << what;
#endif
            server.reset();
        }
    }
    for (auto const &[what, count] : ends)
        std::cout << "[  ENDS    ] a client that leaves right after its handshake: " << count << " x " << what << '\n';
}

// A lingering session asked for a write pass at EVERY pass of its loop -- a tick
// that calls `ready_to_write()` on every session it holds -- reads its peer as one not asked does: its write pass
// reads what the peer sent (`linger_drain()`), so its peer's close ends it as it ends the control, well before its bound.
TEST_F(TlsCloseNotify, ALingeringSessionAskedAtEveryPassEndsAtItsPeersCloseAsTheUnaskedOneDoes) {
    int took[2] = {-1, -1}; // passes of the loop, each followed by a millisecond's sleep: a stop of the host is one of them
    for (const bool asked : {false, true}) {
        SCOPED_TRACE(asked ? "asked at every pass" : "control: not asked");
        RawContext context{RawContext::role::client};
        RawPeer    peer{context, RawContext::role::client};
        ASSERT_NO_FATAL_FAILURE(lingering_session_asked(peer, [](auto &) {}, false, 20s, false));
        end_the_stream(peer, PeerEnd::close_notify);
        int passes = 0;
        while (passes < 1000 && state.destroyed == 0) { // its bound, 20 s, is far past them
            if (asked)
                for (auto &[id, session] : server->sessions())
                    session->ready_to_write();
            qb::io::async::run(EVRUN_NOWAIT);
            ++passes;
            std::this_thread::sleep_for(1ms);
        }
        took[asked] = passes;
        std::cout << "[ LINGER   ] bound 20 s, the peer closed, " << (asked ? "asked at every pass" : "not asked") << ": ended after " << passes
                  << " passes\n";
        EXPECT_EQ(state.destroyed, 1) << "the session was deaf to its peer's close";
        server.reset();
    }
    EXPECT_LE(took[1], std::max(10 * took[0], 100)) << "asked, it ended long after the control (" << took[0] << " passes)";
}

// The same session whose peer is STILL SENDING (the peer the linger exists for, Huly QB-1089): asked at every pass or not, each
// dispatch of it reads its socket, and it takes each record of its peer before the next one leaves. Counted at that socket:
// how much a peer can send meanwhile is what the system's buffers hold.
TEST_F(TlsCloseNotify, ALingeringSessionAskedAtEveryPassReadsAPeerStillSending) {
    for (const bool asked : {false, true}) {
        SCOPED_TRACE(asked ? "asked at every pass" : "control: not asked");
        RawContext context{RawContext::role::client};
        RawPeer    peer{context, RawContext::role::client};
        ASSERT_NO_FATAL_FAILURE(lingering_session_asked(peer, [](auto &) {}, false, 60s, false));
        auto &session = *server->sessions().begin()->second;
        ASSERT_NO_FATAL_FAILURE(inject_once::watch(session.transport()));
        BIO *const        taken   = SSL_get_rbio(session.transport().ssl_handle());
        BIO *const        given   = SSL_get_wbio(peer.ssl);
        const auto        before  = BIO_number_written(given); // read already: the session has answered it
        const auto        give_up = steady::now() + kHangBound;
        const std::string record(1024, 'u');
        for (int sent = 0; sent < 100; ++sent) {
            SCOPED_TRACE("record " + std::to_string(sent));
            ERR_clear_error();
            ASSERT_EQ(SSL_write(peer.ssl, record.data(), static_cast<int>(record.size())), static_cast<int>(record.size()));
            do {
                ASSERT_LT(steady::now(), give_up) << "the session does not read its peer";
                const auto reads = inject_once::seen.reads;
                if (asked)
                    session.ready_to_write();
                const bool dispatched = events_in(1) != 0;
                ASSERT_EQ(state.destroyed, 0) << "the session ended before its bound with its peer still sending";
                if (dispatched) {
                    ASSERT_GT(inject_once::seen.reads, reads) << "a dispatch of the session read nothing of its peer";
                }
            } while (BIO_number_read(taken) != BIO_number_written(given) - before);
        }
        inject_once::watched = false; // its socket goes with the server
        server.reset();
    }
}

// Huly QB-1284: a STARTTLS negotiation that fails hands a typed
// completion the same value the thread's error carries -- its own call's error, else ECONNABORTED --, in the system's
// category: a refusal by decision, a read the peer reset, the peer's end of stream inside the negotiation.
TEST_F(TlsCloseNotify, AStarttlsNegotiationsFailureIsHandedTypedAsTheThreadsErrorTellsIt) {
    namespace t = tls_close_notify_l1_test;
    ASSERT_EQ(listener.set_nonblocking(true), 0);
    const qb::io::uri remote{"tcp://127.0.0.1:" + std::to_string(port)};
    struct seen {
        bool            called = false;
        int             slot   = -1;
        std::error_code code;
    };
    const auto typed = [](seen &s) {
        return [&s](qb::io::tcp::ssl::socket &&socket, std::error_code const &code) {
            s.slot   = qb::io::socket::get_last_errno();
            s.called = true;
            s.code   = code;
            if (socket.is_open())
                socket.close();
        };
    };
    struct row {
        char const                                *what;
        std::function<void(seen &)>                connect;
        std::function<void(qb::io::tcp::socket &)> peer;
        int                                        expected;
    };
    const row rows[] = {
        {"a refusal by decision",
         [&](seen &s) { qb::io::async::tcp::starttls_connect<qb::io::tcp::ssl::socket, declining_negotiator>(remote, typed(s), 60s, false); },
         [](qb::io::tcp::socket &) {}, ECONNABORTED},
        {"its read reset by the peer",
         [&](seen &s) { qb::io::async::tcp::starttls_connect<qb::io::tcp::ssl::socket, t::reading_negotiator>(remote, typed(s), 60s, false); },
         [](qb::io::tcp::socket &peer) { reset_connection(peer); }, ECONNRESET},
        {"the peer's end of stream inside the negotiation",
         [&](seen &s) { qb::io::async::tcp::starttls_connect<qb::io::tcp::ssl::socket, t::reading_negotiator>(remote, typed(s), 60s, false); },
         [](qb::io::tcp::socket &peer) { static_cast<void>(::shutdown(peer.native_handle(), QB_SD_SEND)); }, ECONNABORTED},
    };
    for (auto const &r : rows) {
        SCOPED_TRACE(r.what);
        seen s;
        r.connect(s);
        std::this_thread::sleep_for(20ms);
        qb::io::tcp::socket its_peer;
        ASSERT_TRUE(takes_the_next(listener, its_peer));
        r.peer(its_peer);
        ASSERT_TRUE(pump_while_not([&] { return s.called; }, kWithinTheLinger)) << "the connector never completed";
        std::cout << "[  TYPED   ] " << r.what << ": the code " << s.code.category().name() << " " << s.code.value() << ", the thread's error "
                  << spelled(s.slot) << '\n';
        EXPECT_EQ(s.code, std::error_code(r.expected, std::system_category()));
        EXPECT_EQ(s.code, std::error_code(s.slot, std::system_category())) << "the typed code is not what the thread's error tells";
        its_peer.close();
    }
}

// Huly QB-1284: a write after the PEER's close_notify was read. OpenSSL lets this side
// write on (TLS 1.3's half-close): measured on 3.0.13 (CI's Linux rows), 3.5.9 and 4.1.0 -- the write is taken, 1 octet,
// no error. The case prints what the write did and asserts that nothing was recorded, on every version: the reading
// that 3.0 and 3.1 refuse it with SSL_ERROR_ZERO_RETURN was false (3.0.13 measured, in a CI run).
TEST_F(TlsCloseNotify, AWriteAfterThePeersCloseNotifyIsTakenAndRecordsNothing) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
    ASSERT_NO_FATAL_FAILURE(settle(peer, client));
    ASSERT_EQ(peer.close_notify(), 0);
    char       octet    = 0;
    int        got      = 0;
    const auto deadline = steady::now() + kWithinTheLinger;
    while ((got = client.read(&octet, 1)) == 0 && steady::now() < deadline)
        std::this_thread::sleep_for(1ms);
    ASSERT_EQ(got, -1) << "the client never read the peer's close_notify";
    ASSERT_NE(SSL_get_shutdown(client.ssl_handle()) & SSL_RECEIVED_SHUTDOWN, 0) << "the case proves nothing: no close_notify read";
    qb::io::socket::set_last_errno(EWOULDBLOCK);
    const int wrote = client.write("x", 1);
    const int error = qb::io::socket::get_last_errno();
    std::cout << "[  WRITE   ] OpenSSL " << OPENSSL_VERSION_TEXT << ", a write after the peer's close_notify: " << wrote
              << ", the thread's error " << spelled(error) << ", " << recorded(client) << '\n';
    EXPECT_FALSE(client.tls_failure()) << "a write after the peer's end recorded a failure: " << recorded(client);
    static_cast<void>(client.disconnect());
    client.close();
}

// Huly QB-1284 (measured): a write whose SOCKET write fails after the peer's close_notify
// was read -- the peer sends its close_notify and resets, this side reads it and writes until the socket refuses. Part
// one asks OpenSSL itself (a raw SSL_write()) and asserts its answer by what tells the record layers apart: one that
// queues the system error of a failed write -- 3.5.9 and 4.1.0 here -- answers SSL_ERROR_SYSCALL (5); one that queues
// none -- 3.0.13, CI's Linux rows -- answers SSL_ERROR_ZERO_RETURN (6), SSL_get_error()'s last test once the peer's
// close_notify was read: write()'s ZERO_RETURN label. The socket's error is the code the record layer queued, else the
// thread's (errno; WSAGetLastError() on Windows, which OpenSSL's socket BIO reports through). Part two asserts what
// write() tells, whichever answer: -1, the socket's own error for the reset (is_the_peers_reset()), nothing recorded --
// and one rule on every version: after a write the socket refused, disconnect() attempts no write into it (Huly
// QB-1284), whichever arm answered -- the line names it, by part one's answer: ZERO_RETURN on OpenSSL 3.0, where the arm
// recorded nothing of this side's end before, SYSCALL where the record layer queues the socket's error.
TEST_F(TlsCloseNotify, AWriteTheSocketRefusesAfterThePeersCloseNotifyIsToldTheSocketsError) {
    const std::string chunk(1024, 'w');
    int               arm = 0; // part one's answer: the arm write() met, on this version
    for (const bool raw : {true, false}) {
        SCOPED_TRACE(raw ? "OpenSSL's own answer" : "write()'s");
        RawContext               context{RawContext::role::server};
        RawPeer                  peer{context, RawContext::role::server};
        qb::io::tcp::ssl::socket client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client));
        ASSERT_NO_FATAL_FAILURE(settle(peer, client));
        ASSERT_EQ(peer.close_notify(), 0);
        char       octet    = 0;
        int        got      = 0;
        const auto deadline = steady::now() + kWithinTheLinger;
        while ((got = client.read(&octet, 1)) == 0 && steady::now() < deadline)
            std::this_thread::sleep_for(1ms);
        ASSERT_EQ(got, -1) << "the client never read the peer's close_notify";
        ASSERT_NE(SSL_get_shutdown(client.ssl_handle()) & SSL_RECEIVED_SHUTDOWN, 0) << "no close_notify read";
        reset_connection(peer.tcp);
        std::this_thread::sleep_for(20ms); // the reset arrives
        int  answer = 0, error = 0, wrote = 0, writes = 0;
        bool system_queued = false; // the failed write left an ERR_LIB_SYS entry: the record layer raised the socket's error
        for (; writes < 2000; ++writes) {
            if (raw) {
                ERR_clear_error();
                wrote = SSL_write(client.ssl_handle(), chunk.data(), static_cast<int>(chunk.size()));
                if (wrote <= 0) {
                    const int thread_error = qb::io::socket::get_last_errno(); // errno; WSAGetLastError() on Windows
                    answer                 = SSL_get_error(client.ssl_handle(), wrote);
                    const auto queued      = ERR_peek_error();
                    system_queued          = queued != 0 && ERR_GET_LIB(queued) == ERR_LIB_SYS;
                    // The socket's error: the system code the record layer queued, else the thread's right after the write.
                    error = system_queued ? ERR_GET_REASON(queued) : thread_error;
                    break;
                }
            } else {
                wrote = client.write(chunk.data(), chunk.size());
                if (wrote < 0) {
                    error = qb::io::socket::get_last_errno();
                    break;
                }
            }
            std::this_thread::sleep_for(1ms);
        }
        std::cout << "[  WRITE   ] " << OPENSSL_VERSION_TEXT << ", " << (raw ? "SSL_write()" : "write()") << " after the peer's close_notify "
                  << "and reset: " << wrote << " after " << writes << " writes taken, SSL_get_error " << answer << ", the error "
                  << spelled(error) << ", " << recorded(client) << (raw ? (system_queued ? ", a system error queued" : ", nothing queued") : "")
                  << '\n';
        ASSERT_LT(writes, 2000) << "the socket never refused a write: the case reaches nothing";
        if (raw) {
            EXPECT_EQ(wrote, -1);
            EXPECT_EQ(answer, system_queued ? SSL_ERROR_SYSCALL : SSL_ERROR_ZERO_RETURN)
                << (system_queued ? "the record layer queued the socket's error" : "nothing queued, the peer's close_notify read");
            EXPECT_TRUE(is_the_peers_reset(error)) << "not the socket's error for the reset: " << spelled(error);
            arm = answer;
        } else {
            EXPECT_EQ(wrote, -1);
            EXPECT_TRUE(is_the_peers_reset(error)) << "not the socket's error for the reset: " << spelled(error);
            EXPECT_FALSE(client.tls_failure()) << "a write refused after the peer's end recorded a failure: " << recorded(client);
            // What the rule changes, read right after the refused write: this side's end recorded (SSL_SENT_SHUTDOWN) --
            // by the arm this version meets, SYSCALL or ZERO_RETURN (part one's answer). Without it the disconnect()
            // below would call SSL_shutdown() on the connection, whatever it then managed to write. Read only where the
            // session is not in init: OpenSSL 4 ends the session at the refused write (SSL_in_init() true, measured on
            // 4.1.1), and the end is then recorded by nothing -- the count of writes below holds that version.
            const bool        in_init  = SSL_in_init(client.ssl_handle()) != 0;
            const int         shut     = SSL_get_shutdown(client.ssl_handle());
            const char *const arm_name = arm == SSL_ERROR_ZERO_RETURN ? "SSL_ERROR_ZERO_RETURN"
                                         : arm == SSL_ERROR_SYSCALL   ? "SSL_ERROR_SYSCALL"
                                                                      : "another answer";
            std::cout << "[  SHUT    ] " << OPENSSL_VERSION_TEXT << ", after the write the socket refused (arm " << arm_name
                      << "): " << ((shut & SSL_SENT_SHUTDOWN) != 0 ? "SENT" : "-") << "|"
                      << ((shut & SSL_RECEIVED_SHUTDOWN) != 0 ? "RECEIVED" : "-")
                      << (in_init ? ", the session in init: OpenSSL ended it, nothing to record" : "") << '\n';
            if (!in_init) {
                EXPECT_NE(shut & SSL_SENT_SHUTDOWN, 0)
                    << "the write the socket refused recorded no end of this side (the arm met: " << arm_name << ")";
            }
            ASSERT_NO_FATAL_FAILURE(count_write_attempts(client.ssl_handle()));
            static_cast<void>(client.disconnect());
            std::cout << "[  ARM     ] " << OPENSSL_VERSION_TEXT << ", write() met "
                      << (arm == SSL_ERROR_ZERO_RETURN ? "SSL_ERROR_ZERO_RETURN"
                                                       : (arm == SSL_ERROR_SYSCALL ? "SSL_ERROR_SYSCALL" : "another answer"))
                      << " (" << arm << "); disconnect() after it attempted " << g_write_attempts << " write(s)\n";
            EXPECT_EQ(g_write_attempts, 0u) << "disconnect() wrote into a connection whose socket refused the write";
        }
        client.close();
    }
}
