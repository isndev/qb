/**
 * @file qb/tests/io/system/tls/tls-read-wants-write.cpp
 * @brief A TLS read that must WRITE before it can read goes on when the socket can take that write (Huly QB-1270).
 *
 * `SSL_read()` writes when a handshake message must answer what it read: a TLS 1.2 client answers its server's
 * HelloRequest with a ClientHello, a server that allows a client's renegotiation answers its ClientHello, a TLS 1.3
 * client answers a post-handshake CertificateRequest with its Certificate and Finished. When the socket cannot take
 * that write now, OpenSSL says so: `SSL_ERROR_WANT_WRITE` from a read, or `SSL_ERROR_SYSCALL` with an error the io
 * layer makes the call again after (`ENOBUFS`, `EINTR`). The peer usually waits for that message before it sends
 * anything more, so a read that waits for READABILITY waits for ever -- the connection stalls until a timeout --, and
 * a read that takes `ENOBUFS` for a reset ends a connection OpenSSL lets go on.
 *
 * The cases drive qb's io objects -- a standalone `io<>` client, a server session, an `input<>` and an `output<>`
 * object -- against a raw OpenSSL peer on the same thread. The socket refuses the read's write through a BIO that wraps
 * the socket BIO (`shared/tls_wrapping_bio.h`): once -- exactly what OpenSSL sees of a full send buffer, a write
 * answered "try again" with the retry flag set, or of a socket that fails one write, no retry flag --, the socket
 * itself writable; or for as long as a REAL full socket reports no room (`fill_send_buffer()`: a peer that reads none of
 * a fill larger than its window, the socket then held full -- `hold_full()`), where writability comes only when the
 * peer reads. What is measured is whether the io layer watches writability for such a read and reads again
 * when it comes, and readability for a write that waits for the peer.
 *
 * - **Answered**: the renegotiation completes and the data the peer sends after it is read and answered, within a
 *   bound sized for a loaded host (the mechanism takes a few loop passes).
 * - **Not a write the read makes**: a TLS 1.3 KeyUpdate the peer requests is answered by this side's next WRITE
 *   (OpenSSL's choice, RFC 8446 4.6.3: before its next application data), never by the read: measured, nothing to wait
 *   for there.
 * - **OpenSSL's state is the judge**: a socket error the read's write met is retried where OpenSSL keeps the session
 *   (every OpenSSL 3 measured, and OpenSSL 4.1.0 for a handshake write), and reported aborted where it ended it.
 * - **Destroyed in a handler of those places**: a client derived from `destructible_in_handlers<T>` destroyed in the
 *   `pending_write` of a renegotiation the read drives -- by a dispatch its loop killed too --, of a write its first
 *   handshake holds, in the `eof` of a slice a resume asked for, or in `on(event::handshake&&)`: nothing of it is read
 *   after the handler (the TCP places: tcp/destroyed-in-handler.cpp).
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup IO
 */

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#if !defined(_WIN32)
#include <poll.h>
#include <unistd.h>
#endif

#include <gtest/gtest.h>

#include <openssl/err.h>
#include <openssl/ssl.h>

#include <qb/io/async.h>
#include <qb/io/async/destructible.h>
#include <qb/io/protocol/handshake.h>
#include <qb/io/protocol/text.h>
#include <qb/io/stream.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>
#include <qb/io/tcp/ssl/listener.h>
#include <qb/io/tcp/ssl/socket.h>
#include <qb/io/transport/stcp.h>
#include <qb/system/allocator/pipe.h>

#include "../../shared/close_after_peer_support.h"
#include "../../shared/loop_kill.h"
#include "../../shared/loopback_fixture.h"
#include "../../shared/ssl_fixtures.h"
#include "../../shared/tls_wrapping_bio.h"
#include "../../shared/wrapped_tls_socket.h"

using namespace std::chrono_literals;

namespace tls_read_wants_write_test {

using namespace qb::io::test::close_after_peer;

/// How long a case waits for what must happen: the mechanism takes a few loop passes, the bound a loaded host.
constexpr auto kBound = kHangBound;

/// Runs the loop until `happened()`, or `kBound`: what a case needs to HAVE happened before it goes on -- a read's
/// handshake write attempted, a record taken in half, a flight out -- is waited for, never given a fixed time. A
/// `pump(50ms)` stood there, and a host that took longer failed a "the case proves nothing" by its clock (the macOS
/// CI, Huly QB-1283). The asserts that follow say which part did not happen. What must NOT have
/// happened keeps its fixed window, a `pump()` after this: a quiet window is the right shape for that.
template <typename Pred>
void
wait_for(Pred &&happened) {
    static_cast<void>(pump_while_not(std::forward<Pred>(happened), kBound));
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
 * @brief The peer: OpenSSL over a plain TCP socket, non-blocking, pumped by the test's thread -- which is the loop's.
 * @details Every pump runs one loop pass, then one `SSL_read()`: what any OpenSSL program does with the connection, a
 *          handshake in progress included (OpenSSL drives it from the read).
 */
class RawPeer {
    RawContext::role _role;

public:
    qb::io::tcp::socket tcp;
    SSL                *ssl = nullptr;
    std::string         received;                ///< The application octets read so far.
    int                 failed = SSL_ERROR_NONE; ///< The first error a read met that was not "try again".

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

    /// One loop pass, then one read: the application octets kept, a handshake in progress driven.
    void
    pump_once() {
        qb::io::async::run(EVRUN_NOWAIT);
        read_once();
    }

    /// One read: the application octets kept, a handshake in progress driven.
    void
    read_once() {
        char buffer[4096];
        ERR_clear_error();
        const int n = SSL_read(ssl, buffer, static_cast<int>(sizeof(buffer)));
        if (n > 0) {
            received.append(buffer, static_cast<std::size_t>(n));
            return;
        }
        const int error = SSL_get_error(ssl, n);
        if (error != SSL_ERROR_WANT_READ && error != SSL_ERROR_WANT_WRITE && failed == SSL_ERROR_NONE)
            failed = error;
    }

    /// Pumps until `done()` or the bound: whether `done()` held.
    template <typename Pred>
    [[nodiscard]] bool
    pump_until(Pred &&done, std::chrono::milliseconds budget = kBound) {
        const auto deadline = steady::now() + budget;
        while (!done()) {
            if (steady::now() >= deadline)
                return false;
            pump_once();
            if (!done())
                std::this_thread::sleep_for(1ms);
        }
        return true;
    }

    /// Writes `what` whole, the loop running meanwhile.
    [[nodiscard]] bool
    write(std::string_view what, std::chrono::milliseconds budget = kBound) {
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
};

/// Whether the system reports `fd` writable now: what a loop that watches writability would be told.
bool
writable_now(::socket_type fd) {
#if defined(_WIN32)
    WSAPOLLFD p{};
    p.fd     = fd;
    p.events = POLLWRNORM;
    return ::WSAPoll(&p, 1, 0) == 1 && (p.revents & POLLWRNORM) != 0;
#else
    pollfd p{};
    p.fd     = fd;
    p.events = POLLOUT;
    return ::poll(&p, 1, 0) == 1 && (p.revents & POLLOUT) != 0;
#endif
}

/// Whether the system reports `fd` readable now: octets its peer sent have arrived, read or not.
bool
readable_now(::socket_type fd) {
#if defined(_WIN32)
    WSAPOLLFD p{};
    p.fd     = fd;
    p.events = POLLRDNORM;
    return ::WSAPoll(&p, 1, 0) == 1 && (p.revents & POLLRDNORM) != 0;
#else
    pollfd p{};
    p.fd     = fd;
    p.events = POLLIN;
    return ::poll(&p, 1, 0) == 1 && (p.revents & POLLIN) != 0;
#endif
}

/**
 * @brief Holds a socket whose send queue holds octets its peer has not taken full, in what the system reports: no room
 *        until its peer reads. Linux and Windows take a send buffer shrunk under what the socket holds (measured: no
 *        room reported). XNU takes the send low-water mark, capped at the buffer: room only once the send queue is
 *        empty (its socket code; asserted below on the macOS runner). Linux refuses that option.
 */
void
hold_full(qb::io::tcp::ssl::socket &socket) {
#if defined(__APPLE__)
    ASSERT_EQ(socket.set_optval(SOL_SOCKET, SO_SNDLOWAT, (std::numeric_limits<int>::max)()), 0);
#else
    ASSERT_EQ(socket.set_optval(SOL_SOCKET, SO_SNDBUF, 1), 0); // the system's least: under what the socket holds
#endif
    ASSERT_FALSE(writable_now(socket.native_handle())) << "the case proves nothing: the socket reports room";
}

/**
 * @brief Whether `socket`'s send queue holds octets its peer has not taken: a fill larger than the peer's receive buffer.
 *        XNU gives an accepted socket a receive buffer of its own (measured on the macOS runner: 324 984 octets with
 *        `kPeerWindow` set on the listener), and its peer took a `kFill` whole -- `SO_NWRITE` 0, the socket writable
 *        whatever its low-water mark. Linux and Windows keep the listener's window, which one `kFill` outgrows
 *        (measured): nothing is asked of them.
 */
bool
holds_unsent(qb::io::tcp::ssl::socket &socket) {
#if defined(__APPLE__)
    int       queued = 0;
    socklen_t length = sizeof(queued);
    return ::getsockopt(socket.native_handle(), SOL_SOCKET, SO_NWRITE, &queued, &length) == 0 && queued > 0;
#else
    static_cast<void>(socket);
    return true;
#endif
}

/**
 * @brief A BIO in front of the socket BIO an `SSL` object writes through: it refuses the next write once -- "try again",
 *        the retry flag set, which is what a socket BIO answers for a send buffer that is full (`EWOULDBLOCK`) --, or
 *        every write while the system reports the socket full (the loop's own view of it: a system may take a small
 *        write it reports no room for, Linux appends one to a segment not yet sent), or fails the next write once with
 *        a system error and no retry flag (what a socket BIO answers for `ENOBUFS`); and counts every write the `SSL`
 *        object attempts. `install_reads()` puts a second one in front of the BIO it reads through, which fails the
 *        next read once the same way (`read_fail_with`). Each wraps the socket BIO, never chained onto it: OpenSSL
 *        before 3.5.6 leaks the socket BIO of a chain (`shared/tls_wrapping_bio.h`).
 */
namespace refuse {
int         would_block = 0;     ///< How many next writes are refused "try again".
bool        while_full  = false; ///< Every write is refused "try again" while the system reports the socket full.
int         fail_with   = 0;     ///< The system error the next write fails with, once; 0: none.
std::size_t attempts    = 0;     ///< Writes attempted through the wrapper, refused or not.
int         half_once   = 0;     ///< How many next writes are taken in half: a record OpenSSL then holds unwritten.
bool        hold        = false; ///< Every write is refused "try again" -- set by a half-taken write, cleared by the case.
int         hold_with   = 0;     ///< While held, the system error every write fails with (no retry flag); 0: "try again".

int
write(BIO *self, BIO *inner, const char *in, int size) {
    ++attempts;
    if (half_once > 0 && size > 1) {
        --half_once;
        hold = true;
        return qb::io::test::tls_wrapping_bio::forward_write(self, inner, in, size / 2);
    }
    if (hold) {
        if (hold_with != 0) {
            qb::io::socket::set_last_errno(hold_with);
            return -1;
        }
        BIO_set_retry_write(self);
        return -1;
    }
    if (while_full) {
        int fd = -1;
        if (BIO_get_fd(inner, &fd) >= 0 && !writable_now(static_cast<::socket_type>(fd))) {
            BIO_set_retry_write(self);
            return -1;
        }
    }
    if (would_block > 0) {
        --would_block;
        BIO_set_retry_write(self);
        return -1;
    }
    if (const int error = std::exchange(fail_with, 0)) {
        qb::io::socket::set_last_errno(error);
        return -1;
    }
    return qb::io::test::tls_wrapping_bio::forward_write(self, inner, in, size);
}

/// The wrapper in front of the socket BIO `ssl` writes through, from here on: the descriptor stays the socket's.
void
install(SSL *ssl) {
    qb::io::test::tls_wrapping_bio::wrapper<&refuse::write, &qb::io::test::tls_wrapping_bio::forward_read>::install(ssl, true);
    attempts = 0;
}

int         read_fail_with = 0; ///< The system error the next read fails with, once (no retry flag); 0: none.
std::size_t read_attempts  = 0; ///< Reads attempted through the wrapper, failed or not.

int
read(BIO *self, BIO *inner, char *out, int size) {
    ++read_attempts;
    if (const int error = std::exchange(read_fail_with, 0)) {
        qb::io::socket::set_last_errno(error);
        return -1;
    }
    return qb::io::test::tls_wrapping_bio::forward_read(self, inner, out, size);
}

/// The wrapper in front of the socket BIO `ssl` reads through, from here on (`read_fail_with`).
void
install_reads(SSL *ssl) {
    qb::io::test::tls_wrapping_bio::wrapper<&qb::io::test::tls_wrapping_bio::forward_write, &refuse::read>::install(ssl, false);
    read_attempts = 0;
}
} // namespace refuse

/// Finished messages a raw peer read, counted by its message callback.
int g_finished_read = 0;

/// Whether OpenSSL ended `ssl`'s session: its error state, which `SSL_state_string()` names "SSLERR".
bool
in_error_state(SSL *ssl) {
    const char *state = SSL_state_string(ssl);
    return state && std::string_view(state) == "SSLERR";
}

/// The events an io object's watcher watches, spelled.
std::string
spell(int events) {
    std::string out;
    if (events & EV_READ)
        out += "EV_READ";
    if (events & EV_WRITE)
        out += out.empty() ? "EV_WRITE" : "|EV_WRITE";
    return out.empty() ? "nothing" : out;
}

/// A standalone TLS client: answers "pong" to every "ping".
/// `read_wants_write()`: the mark a read that must write first leaves. A qb without it (3.3, the witnesses' red run) has
/// no premise to hold there.
template <typename Socket>
bool
read_mark(Socket &socket) {
    if constexpr (requires { socket.read_wants_write(); })
        return socket.read_wants_write();
    else
        return true;
}

class PingClient : public qb::io::use<PingClient>::tcp::ssl::client<> {
public:
    using Protocol = qb::protocol::text::command<PingClient>;

    std::size_t pings                 = 0;
    std::size_t disconnected          = 0;
    int         reason                = -99;
    int         system_error          = -99;
    bool        answer                = true;  ///< Whether a "ping" is answered.
    std::size_t answered_in_handshake = 0;     ///< Answers queued while a handshake after the first was under way.
    bool        arm_on_ping           = false; ///< Whether a "ping" makes an empty arm (`publish()` with no operand).
    bool        marked_at_arm         = false; ///< `read_wants_write()` when that arm was made: the read's mark.

    void
    on(Protocol::message &&message) {
        if (message.text == "ping") {
            ++pings;
            if (answer) {
                if (SSL_in_init(this->transport().ssl_handle()) == 1) // OpenSSL's own: the witness builds on qb 3.3 too
                    ++answered_in_handshake;
                *this << "pong\n";
            }
            if (arm_on_ping) {
                marked_at_arm = read_mark(this->transport());
                this->publish();
            }
        }
    }

    void
    on(qb::io::async::event::disconnected &&event) {
        ++disconnected;
        reason       = event.reason;
        system_error = event.error_code.value();
    }

    std::size_t pending_writes         = 0;     ///< `pending_write` events: a write pass that left output queued.
    bool        throw_in_pending_write = false; ///< Whether `pending_write` throws (Huly QB-1283).
    void
    on(qb::io::async::event::pending_write &&) {
        ++pending_writes;
        if (throw_in_pending_write)
            throw std::runtime_error("client: on(pending_write) threw");
    }

    std::size_t eos = 0; ///< `eos` events: what was queued, or an empty arm, written.
    void
    on(qb::io::async::event::eos &&) {
        ++eos;
    }

    std::size_t eofs = 0; ///< `eof` events: read passes that left nothing unread, the ones that found nothing included.
    void
    on(qb::io::async::event::eof &&) {
        ++eofs;
    }

    /// What the object's watcher watches now.
    [[nodiscard]] int
    watching() const noexcept {
        return this->_async_event.events;
    }

    /// A readiness of the socket the loop held when the reading was suspended: dispatched all the same.
    void
    feed_readiness() {
        this->_async_event.feed_event(EV_READ);
    }

    /// The two resets of `io<>` a program makes between one connection and the next: protected, made reachable.
    void
    reset_state() {
        this->reset_io_state();
    }
    void
    reset_connection() {
        this->reset_for_reconnect();
    }
};

/// Loop passes a waiting case counts events over, and how many a connection with nothing to do may be dispatched in
/// them: none of its own -- a writable socket watched for a write that waits for the peer is dispatched on every pass.
constexpr int         kPasses     = 200;
constexpr std::size_t kIdleEvents = 2;

/// More than four TLS records (16 KiB each): what a write the read pass makes again cannot take in one call.
constexpr std::size_t kBulk = std::size_t{80} << 10;

/// The fill of a real send buffer, and the receive buffer of the peer that reads none of it: the fill outgrows it.
constexpr std::size_t kFill      = std::size_t{96} << 10; // under what a send buffer may hold (Linux: wmem_max)
constexpr std::size_t kFillBound = std::size_t{8} << 20;  // what a fill may grow to on XNU (holds_unsent())

/// What `ssl::socket` reports for a socket error OpenSSL ended the session on (OpenSSL 4): the connection aborted.
#if defined(_WIN32)
constexpr int kSessionAborted = WSAECONNABORTED;
#else
constexpr int kSessionAborted = ECONNABORTED;
#endif
constexpr int kPeerWindow = 8192;

/// A standalone object on `output<>` alone over a TLS socket: it writes what it is given.
class PushOutput : public qb::io::async::output<PushOutput> {
    qb::io::tcp::ssl::socket  _transport;
    qb::allocator::pipe<char> _out;

public:
    std::size_t disconnected           = 0;
    int         reason                 = -99;
    std::size_t pending_writes         = 0;     ///< `pending_write` events: a write pass that left output queued.
    bool        throw_in_pending_write = false; ///< Whether `pending_write` throws (Huly QB-1283).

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
    on(qb::io::async::event::disconnected &&event) noexcept {
        ++disconnected;
        reason = event.reason;
    }
    void
    on(qb::io::async::event::pending_write &&) {
        ++pending_writes;
        if (throw_in_pending_write)
            throw std::runtime_error("output: on(pending_write) threw");
    }
    [[nodiscard]] int
    watching() const noexcept {
        return this->_async_event.events;
    }
};

/// A standalone object on `input<>` alone over a TLS socket: it reads, counts the "ping" lines, and answers nothing.
class PingInput : public qb::io::async::input<PingInput> {
    qb::io::tcp::ssl::socket  _transport;
    qb::allocator::pipe<char> _in;

public:
    using Protocol = qb::protocol::text::command<PingInput>;

    std::size_t pings        = 0;
    std::size_t disconnected = 0;
    int         system_error = -99;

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
    on(Protocol::message &&message) {
        if (message.text == "ping")
            ++pings;
    }
    void
    on(qb::io::async::event::disconnected &&event) noexcept {
        ++disconnected;
        system_error = event.error_code.value();
    }

    [[nodiscard]] int
    watching() const noexcept {
        return this->_async_event.events;
    }

    /// A readiness of the socket the loop held when the reading was suspended: dispatched all the same.
    void
    feed_readiness() {
        this->_async_event.feed_event(EV_READ);
    }
};

// One server session per case: what it saw.
struct State {
    std::size_t pings                  = 0;
    std::size_t disconnected           = 0;
    int         system_error           = -99;
    SSL        *ssl                    = nullptr;
    int         refuse_first           = 0;     ///< The session's first writes refused "try again": its handshake flight.
    int         fail_first             = 0;     ///< ...or the first one failed once with this system error.
    bool        greet                  = false; ///< The session queues a greeting before its handshake completed.
    bool        suspend                = false; ///< The session's reading is suspended as soon as the server holds it.
    std::size_t pending_writes         = 0;     ///< `pending_write` events: a write pass that left output queued.
    bool        throw_in_pending_write = false; ///< Whether the session's `pending_write` throws (Huly QB-1283).
    int         reason                 = -99;   ///< The reason the session ended with.
};
State *g_state = nullptr;

class PingServer;

class PingSession : public qb::io::use<PingSession>::tcp::ssl::client<PingServer> {
public:
    using Protocol = qb::protocol::text::command<PingSession>;

    explicit PingSession(IOServer &server)
        : client(server) {}

    void
    on(Protocol::message &&message) {
        if (message.text == "ping") {
            ++g_state->pings;
            *this << "pong\n";
        }
    }
    void
    on(qb::io::async::event::disconnected &&event) {
        ++g_state->disconnected;
        g_state->system_error = event.error_code.value();
        g_state->reason       = event.reason;
    }
    void
    on(qb::io::async::event::pending_write &&) {
        ++g_state->pending_writes;
        if (g_state->throw_in_pending_write)
            throw std::runtime_error("session: on(pending_write) threw");
    }

    /// What the session's watcher watches now.
    [[nodiscard]] int
    watching() const noexcept {
        return this->_async_event.events;
    }
};

class PingServer : public qb::io::use<PingServer>::tcp::ssl::server<PingSession> {
public:
    void
    on(IOSession &session) {
        g_state->ssl = session.transport().ssl_handle();
        if (g_state->refuse_first != 0 || g_state->fail_first != 0) {
            refuse::install(g_state->ssl);
            refuse::would_block = g_state->refuse_first;
            refuse::fail_with   = g_state->fail_first;
        }
        if (g_state->greet)
            session << "hello\n";
        if (g_state->suspend)
            session.pause_reading();
    }
};

class TlsReadWantsWrite : public CleanLoop {
protected:
    State                       state;
    qb::io::tcp::listener       listener; ///< Plain TCP: the raw server peer accepts on it.
    std::uint16_t               port = 0;
    std::unique_ptr<PingServer> server;
    std::uint16_t               server_port = 0;
    std::size_t                 filled      = 0; ///< What the last fill wrote: `kFill`, or more on XNU (holds_unsent()).

    void
    SetUp() override {
        CleanLoop::SetUp();
        g_state                = &state;
        refuse::would_block    = 0;
        refuse::while_full     = false;
        refuse::fail_with      = 0;
        refuse::attempts       = 0;
        refuse::half_once      = 0;
        refuse::hold           = false;
        refuse::hold_with      = 0;
        refuse::read_fail_with = 0;
        refuse::read_attempts  = 0;
        ASSERT_TRUE(qb::io::test::require_ssl_files());
        ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
        port = listener.local_endpoint().port();
        ASSERT_NE(port, 0u);
    }

    void
    TearDown() override {
        server.reset();
        listener.close();
        CleanLoop::TearDown();
        g_state = nullptr;
    }

    /// `client` connected to `peer`, a raw OpenSSL server, both handshakes complete; `before` runs on the client's
    /// `SSL` object before its first handshake message.
    template <typename Before>
    void
    connect_to(RawPeer &peer, qb::io::tcp::ssl::socket &client, Before &&before) {
        client.set_insecure();
        const int ret = client.n_connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
        const int err = qb::io::socket::get_last_errno();
        ASSERT_TRUE(ret == 0 || qb::io::socket_no_error(err)) << "n_connect: " << ret << ", error " << err;
        ASSERT_NE(client.ssl_handle(), nullptr);
        before(client.ssl_handle());
        ASSERT_EQ(listener.accept(peer.tcp), qb::io::SocketStatus::Done);
        ASSERT_NO_FATAL_FAILURE(peer.attach());
        const auto deadline = steady::now() + kBound;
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

    void
    connect_to(RawPeer &peer, qb::io::tcp::ssl::socket &client) {
        connect_to(peer, client, [](SSL *) {});
    }

    /// qb's TLS server listens; `options` are set on its context first.
    void
    start_server(std::uint64_t options) {
        server = std::make_unique<PingServer>();
        server->transport().init(
            qb::io::ssl::Context::server(qb::io::test::ssl_resource_path("cert.pem"), qb::io::test::ssl_resource_path("key.pem")));
        if (options != 0)
            server->transport().set_options(options);
        ASSERT_EQ(server->transport().listen_v4(0, "127.0.0.1"), 0);
        server_port = server->transport().local_endpoint().port();
        server->start();
    }

    /// `peer`, a raw OpenSSL client, connects to qb's TLS server and completes its handshake with the session.
    void
    connect_to_server(RawPeer &peer, std::uint64_t options) {
        ASSERT_NO_FATAL_FAILURE(start_server(options));
        ASSERT_EQ(peer.tcp.connect_v4("127.0.0.1", server_port), qb::io::SocketStatus::Done);
        ASSERT_NO_FATAL_FAILURE(peer.attach());
        const auto deadline = steady::now() + kBound;
        for (;;) {
            qb::io::async::run(EVRUN_NOWAIT);
            const int theirs = peer.handshake_step();
            ASSERT_GE(theirs, 0) << "the raw client's handshake failed";
            if (theirs == 1 && state.ssl != nullptr && SSL_is_init_finished(state.ssl))
                break;
            ASSERT_LT(steady::now(), deadline) << "the handshake did not complete";
            std::this_thread::sleep_for(1ms);
        }
    }

    /**
     * @brief A REAL full send buffer: `client`'s socket holds far more than it may queue, its peer reading nothing --
     *        written whole first (a large send buffer, the peer's window small: `kPeerWindow` on the listener before
     *        the connection; on XNU, whose accepted socket keeps a receive buffer of its own, `kFill` again until the
     *        send queue holds some: `filled`), then held full (`hold_full()`: its send buffer shrunk under what it
     *        holds, or on XNU its send low-water mark raised): the system reports no room until the peer reads
     *        (asserted). OpenSSL holds no record of its own and
     * the io object no output: the write path, which drives a handshake too, has nothing to make again -- the read alone answers the peer. The
     * read's own write is refused by the wrapper while the system reports no room (`refuse::while_full`): a system may still take a small write
     * it reports no room for (Linux appends it to a segment not yet sent, measured), and the loop goes by what the system reports.
     */
    void
    fill_send_buffer(PingClient &client) {
        ASSERT_EQ(client.transport().set_optval(SOL_SOCKET, SO_SNDBUF, 1 << 21), 0);
        filled = 0;
        do {
            client.publish(std::string(kFill, 'f'));
            filled += kFill;
            ASSERT_TRUE(pump_while_not([&] { return client.out().size() == 0u; }))
                << "the case proves nothing: the socket did not take the fill whole";
            pump(20ms);
        } while (!holds_unsent(client.transport()) && filled < kFillBound);
        ASSERT_NO_FATAL_FAILURE(hold_full(client.transport()));
    }

    /// The same through `socket` itself, before an io object owns it.
    void
    fill_directly(qb::io::tcp::ssl::socket &socket) {
        ASSERT_EQ(socket.set_optval(SOL_SOCKET, SO_SNDBUF, 1 << 21), 0);
        const std::string fill(kFill, 'f');
        filled = 0;
        do {
            std::size_t written  = 0;
            const auto  deadline = steady::now() + kBound;
            while (written < fill.size() && steady::now() < deadline) {
                const int n = socket.write(fill.data() + written, fill.size() - written);
                ASSERT_GE(n, 0) << "the fill failed";
                written += static_cast<std::size_t>(n);
            }
            ASSERT_EQ(written, fill.size()) << "the case proves nothing: the socket did not take the fill whole";
            filled += written;
            pump(20ms);
        } while (!holds_unsent(socket) && filled < kFillBound);
        ASSERT_NO_FATAL_FAILURE(hold_full(socket));
    }

    /**
     * @brief A read that waits to write into a REALLY full socket, input queued behind the peer's HelloRequest, while
     *        something else asks for writability too -- `before` the request, or `during` the wait: the loop's events
     *        over `kPasses` passes, then whether the renegotiation completes, the input is read and what was queued
     *        arrives, with one `eos`. OpenSSL reads nothing before the ClientHello leaves: readability watched while
     *        the read waits dispatched it on every pass.
     */
    template <typename Before, typename During>
    void
    read_waits_while_writability_is_asked(char const *what, Before &&before, During &&during) {
        ASSERT_EQ(listener.set_optval(SOL_SOCKET, SO_RCVBUF, kPeerWindow), 0);
        RawContext context{RawContext::role::server, TLS1_2_VERSION};
        RawPeer    peer{context, RawContext::role::server};
        PingClient client;
        client.answer = false;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
        client.start();
        pump(20ms);
        ASSERT_NO_FATAL_FAILURE(fill_send_buffer(client));
        ASSERT_NO_FATAL_FAILURE(refuse::install(client.transport().ssl_handle()));
        refuse::while_full = true;
        before(client);
        pump(20ms);
        ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
        ERR_clear_error();
        ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent";
        ASSERT_TRUE(peer.write("ping\n")) << "the peer could not send behind its HelloRequest";
        // the client reads the HelloRequest and the socket refuses its ClientHello: waited for; then the window of
        // what must not have happened by then -- the connection ended, the input behind the HelloRequest read
        SSL *const ssl = client.transport().ssl_handle();
        wait_for([&] { return (SSL_in_init(ssl) == 1 && refuse::attempts >= 1u) || client.disconnected != 0u; });
        pump(50ms);
        ASSERT_EQ(client.disconnected, 0u) << "the client ended the connection (system error " << client.system_error << ")";
        ASSERT_EQ(SSL_in_init(client.transport().ssl_handle()), 1) << "the case proves nothing: the client did not answer the HelloRequest";
        ASSERT_GE(refuse::attempts, 1u) << "the case proves nothing: the read wrote no ClientHello";
        ASSERT_FALSE(writable_now(client.transport().native_handle())) << "the case proves nothing: the socket reports room";
        ASSERT_EQ(client.pings, 0u) << "the case proves nothing: the input behind the HelloRequest was read";
        const std::size_t eos = client.eos;
        during(client);
        const std::size_t events = events_in(kPasses);
        const std::size_t queued = client.out().size();
        std::cout << "[ MEASURED ] a read waiting to write into a full socket, input queued, " << what << " ("
                  << OpenSSL_version(OPENSSL_VERSION) << "): " << events << " events in " << kPasses << " loop passes, watching "
                  << spell(client.watching()) << ", queued " << queued << '\n';
        EXPECT_LE(events, kIdleEvents) << "the loop was woken while the read waited for the socket to take its write";
        const bool done = peer.pump_until([&] {
            return (client.pings == 1u && peer.received.size() >= filled + queued && SSL_renegotiate_pending(peer.ssl) == 0)
                   || peer.failed != SSL_ERROR_NONE || client.disconnected != 0u;
        });
        pump(20ms);
        std::cout << "[ MEASURED ] ...then " << (done ? "" : "NOT ") << "done: pings " << client.pings << ", the peer read "
                  << peer.received.size() << ", renegotiation pending " << SSL_renegotiate_pending(peer.ssl) << ", eos " << client.eos - eos
                  << ", disconnected " << client.disconnected << '\n';
        EXPECT_TRUE(done) << "the renegotiation, the input or the output never got through";
        EXPECT_EQ(client.disconnected, 0u);
        EXPECT_EQ(peer.received.size(), filled + queued) << "what was queued did not arrive whole";
        EXPECT_EQ(client.eos, eos + 1) << "what was queued, or the empty arm, was not answered by one eos";
    }

    /// The raw server asks `client` (a standalone io object over TLS 1.2) for a renegotiation -- its HelloRequest --
    /// while the client's socket refuses the next write as `refuse_how` says, then sends "ping": whether the
    /// renegotiation completed and the ping was read, with what was measured printed.
    template <typename Client>
    void
    renegotiation_answered(Client &client, RawPeer &peer, std::string_view label, std::function<void()> refuse_how) {
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
        ASSERT_EQ(SSL_version(client.transport().ssl_handle()), TLS1_2_VERSION) << "the case proves nothing: no renegotiation after TLS 1.2";
        client.start();
        pump(20ms);
        ASSERT_NO_FATAL_FAILURE(refuse::install(client.transport().ssl_handle()));
        refuse_how();
        ASSERT_EQ(SSL_renegotiate(peer.ssl), 1) << "the peer could not ask for a renegotiation";
        ERR_clear_error();
        ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent"; // its ClientHello awaited
        const bool renegotiated = peer.pump_until([&] { return SSL_renegotiate_pending(peer.ssl) == 0 || peer.failed != SSL_ERROR_NONE; });
        std::cout << "[ MEASURED ] " << label << " (" << OpenSSL_version(OPENSSL_VERSION)
                  << "): " << (renegotiated && peer.failed == SSL_ERROR_NONE ? "renegotiated" : "NOT renegotiated") << " within "
                  << kBound.count() << " ms; client writes attempted " << refuse::attempts << ", refusals left " << refuse::would_block
                  << ", failure left " << refuse::fail_with << ", disconnected " << client.disconnected << " (system error "
                  << client.system_error << "), watching " << spell(client.watching()) << ", client in init "
                  << SSL_in_init(client.transport().ssl_handle()) << ", want write " << SSL_want_write(client.transport().ssl_handle())
                  << ", OpenSSL error state " << in_error_state(client.transport().ssl_handle()) << ", peer failure " << peer.failed << '\n';
        ASSERT_EQ(refuse::would_block, 0) << "the case proves nothing: the read wrote no ClientHello";
        ASSERT_EQ(refuse::fail_with, 0) << "the case proves nothing: the read wrote no ClientHello";
        ASSERT_TRUE(renegotiated) << "the renegotiation never completed: the client's ClientHello never left";
        ASSERT_EQ(peer.failed, SSL_ERROR_NONE) << "the peer's read failed";
        EXPECT_EQ(client.disconnected, 0u) << "the client ended a connection OpenSSL keeps (system error " << client.system_error << ")";
        if constexpr (requires { client.eos; }) {
            EXPECT_EQ(client.eos, 0u) << "an eos nobody asked for: the writability was the read's";
        }
        ASSERT_TRUE(peer.write("ping\n"));
        EXPECT_TRUE(peer.pump_until([&] { return client.pings == 1u; })) << "the data after the renegotiation was never read";
    }

    /// `client`, a standalone object over TLS 1.2, reads its server's HelloRequest -- the write of its answer refused as
    /// `refuse_how` says -- and its reading is SUSPENDED there (`pause_reading()`), a renegotiation under way that only the
    /// peer's flight completes. The server sends "ping", then answers. Whether the reads OpenSSL needs go on, with the ping
    /// they bring retained and nothing watched once the handshake is over, and whether the resume delivers the ping.
    template <typename Client>
    void
    renegotiation_under_way_at_a_suspension(Client &client, RawPeer &peer, std::string_view label, std::function<void()> refuse_how) {
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
        SSL *const ssl = client.transport().ssl_handle();
        ASSERT_EQ(SSL_version(ssl), TLS1_2_VERSION) << "the case proves nothing: no renegotiation after TLS 1.2";
        client.start();
        pump(20ms);
        ASSERT_NO_FATAL_FAILURE(refuse::install(ssl));
        refuse_how();
        ASSERT_EQ(SSL_renegotiate(peer.ssl), 1) << "the peer could not ask for a renegotiation";
        ERR_clear_error();
        ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent";
        for (int pass = 0; pass < 2000 && refuse::attempts == 0 && client.disconnected == 0u; ++pass) { // no pass after that read
            qb::io::async::run(EVRUN_NOWAIT);
            std::this_thread::sleep_for(1ms);
        }
        ASSERT_GE(refuse::attempts, 1u) << "the case proves nothing: the read wrote no ClientHello";
        ASSERT_EQ(SSL_in_init(ssl), 1) << "the case proves nothing: no renegotiation is under way";
        client.pause_reading();
        ASSERT_TRUE(peer.write("ping\n")) << "the peer could not send behind its HelloRequest";
        const bool renegotiated = peer.pump_until(
            [&] { return SSL_renegotiate_pending(peer.ssl) == 0 || peer.failed != SSL_ERROR_NONE || client.disconnected != 0u; });
        const bool finished = pump_while_not([&] { return SSL_in_init(ssl) == 0 || client.disconnected != 0u; }); // the peer's Finished
        pump(20ms);
        std::cout << "[ MEASURED ] " << label << " (" << OpenSSL_version(OPENSSL_VERSION)
                  << "): " << (renegotiated && peer.failed == SSL_ERROR_NONE ? "renegotiated" : "NOT renegotiated") << ", client in init "
                  << SSL_in_init(ssl) << ", watching " << spell(client.watching()) << ", pings " << client.pings << ", client writes attempted "
                  << refuse::attempts << ", disconnected " << client.disconnected << ", peer failure " << peer.failed << '\n';
        ASSERT_EQ(refuse::would_block, 0) << "the case proves nothing: the read wrote no ClientHello";
        ASSERT_TRUE(renegotiated) << "the renegotiation under way at the suspension never completed: nothing read its peer's answer";
        ASSERT_EQ(peer.failed, SSL_ERROR_NONE) << "the peer's read failed";
        EXPECT_EQ(client.disconnected, 0u);
        EXPECT_TRUE(finished) << "the client never read its peer's Finished";
        EXPECT_EQ(client.pings, 0u) << "a suspended object was handed a message";
        EXPECT_TRUE(client.reading_paused());
        EXPECT_EQ(spell(client.watching()), "nothing") << "the handshake over, a suspended object still watches its socket";
        if constexpr (requires { client.eos; }) {
            EXPECT_EQ(client.eos, 0u) << "an eos nobody asked for: the writability was the read's";
        }
        client.resume_reading();
        EXPECT_TRUE(peer.pump_until([&] { return client.pings == 1u; })) << "what the suspension retained was never delivered";
    }

    /// `client`, whose OpenSSL holds `record`, written in half, and has taken its server's HelloRequest meanwhile: suspended
    /// there, the socket free again.
    void
    suspended_behind_a_held_record(PingClient &client, RawPeer &peer, const std::string &record) {
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
        client.start();
        pump(20ms);
        SSL *const ssl = client.transport().ssl_handle();
        ASSERT_NO_FATAL_FAILURE(refuse::install(ssl));
        refuse::half_once = 1;
        client.publish(record);
        wait_for([&] { return refuse::hold && SSL_want_write(ssl) == 1; });
        ASSERT_TRUE(refuse::hold) << "the case proves nothing: no record was taken in half";
        ASSERT_EQ(SSL_want_write(ssl), 1) << "the case proves nothing: OpenSSL holds no record";
        ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
        ERR_clear_error();
        ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent";
        // the client reads the HelloRequest while its record waits: waited for; then the window of what must not have
        // happened by then -- the connection ended, the renegotiation begun behind the held record
        wait_for([&] { return SSL_renegotiate_pending(ssl) == 1 || client.disconnected != 0u; });
        pump(50ms);
        ASSERT_EQ(client.disconnected, 0u) << "the connection ended while the record was held";
        ASSERT_EQ(SSL_renegotiate_pending(ssl), 1) << "the case proves nothing: the client did not take the HelloRequest";
        ASSERT_EQ(SSL_in_init(ssl), 0) << "the case proves nothing: OpenSSL started the renegotiation behind the held record";
        client.pause_reading();
        refuse::hold = false;
    }

    /// `client`, suspended while its server asks for a renegotiation and sends "ping" behind its request: both wait in the
    /// socket, a readiness the loop held then (`feed_readiness()`) read for nobody, and the resume reads them.
    template <typename Client>
    void
    renegotiation_asked_for_under_a_suspension(Client &client, RawPeer &peer) {
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
        SSL *const ssl = client.transport().ssl_handle();
        ASSERT_EQ(SSL_version(ssl), TLS1_2_VERSION) << "the case proves nothing: no renegotiation after TLS 1.2";
        client.start();
        pump(20ms);
        client.pause_reading();
        ASSERT_EQ(spell(client.watching()), "nothing") << "the case proves nothing: a suspended object watches its socket";
        ASSERT_EQ(SSL_renegotiate(peer.ssl), 1) << "the peer could not ask for a renegotiation";
        ERR_clear_error();
        ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent";
        ASSERT_TRUE(peer.write("ping\n")) << "the peer could not send behind its HelloRequest";
        const auto handle = client.transport().native_handle();
        wait_for([&] { return readable_now(handle); }); // the request has arrived; then the window of what must not happen
        ASSERT_TRUE(readable_now(handle)) << "the case proves nothing: the HelloRequest never arrived";
        for (int dispatch = 0; dispatch < 3; ++dispatch) {
            client.feed_readiness();
            pump(20ms);
        }
        EXPECT_TRUE(readable_now(handle)) << "a suspended object read its socket for nobody";
        EXPECT_EQ(SSL_in_init(ssl), 0);
        EXPECT_EQ(SSL_renegotiate_pending(ssl), 0) << "a suspended object read its peer's HelloRequest";
        EXPECT_EQ(client.pings, 0u) << "a suspended object was handed a message";
        EXPECT_EQ(spell(client.watching()), "nothing") << "a dispatch under the suspension watched the socket again";
        client.resume_reading();
        EXPECT_TRUE(peer.pump_until([&] { return SSL_renegotiate_pending(peer.ssl) == 0 && client.pings == 1u; }))
            << "the resume did not read what had waited";
        EXPECT_TRUE(pump_while_not([&] { return SSL_in_init(ssl) == 0; }));
        EXPECT_EQ(client.disconnected, 0u);
    }
};

} // namespace tls_read_wants_write_test

using namespace tls_read_wants_write_test;

// The witness: a full send buffer refuses the ClientHello the client's read writes to answer its server's HelloRequest.
TEST_F(TlsReadWantsWrite, AClientAnswersARenegotiationItsSocketCouldNotTakeAtOnce) {
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    renegotiation_answered(client, peer, "io<> client, the ClientHello refused once (try again)", [] { refuse::would_block = 1; });
    EXPECT_TRUE(peer.pump_until([&] { return peer.received == "pong\n"; })) << "the client's answer never arrived: " << peer.received;
}

// ...the same write failed once with ENOBUFS (no retry flag: SSL_ERROR_SYSCALL), which the io layer writes again after.
TEST_F(TlsReadWantsWrite, AClientAnswersARenegotiationWhoseClientHelloMetEnobufs) {
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    renegotiation_answered(client, peer, "io<> client, the ClientHello failed once with ENOBUFS", [] { refuse::fail_with = ENOBUFS; });
    EXPECT_TRUE(peer.pump_until([&] { return peer.received == "pong\n"; })) << "the client's answer never arrived: " << peer.received;
}

// ...and with EINTR.
TEST_F(TlsReadWantsWrite, AClientAnswersARenegotiationWhoseClientHelloMetEintr) {
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    renegotiation_answered(client, peer, "io<> client, the ClientHello failed once with EINTR", [] { refuse::fail_with = EINTR; });
    EXPECT_TRUE(peer.pump_until([&] { return peer.received == "pong\n"; })) << "the client's answer never arrived: " << peer.received;
}

// An input<> object, which never writes anything of its own: its read writes the ClientHello all the same.
TEST_F(TlsReadWantsWrite, AnInputObjectAnswersARenegotiationItsSocketCouldNotTakeAtOnce) {
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingInput  input;
    input.switch_protocol<PingInput::Protocol>(input);
    renegotiation_answered(input, peer, "input<> object, the ClientHello refused once (try again)", [] { refuse::would_block = 1; });
}

// A server session whose context allows a client's renegotiation: its read answers the ClientHello.
TEST_F(TlsReadWantsWrite, ASessionAnswersAClientsRenegotiationItsSocketCouldNotTakeAtOnce) {
    RawContext context{RawContext::role::client, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::client};
    ASSERT_NO_FATAL_FAILURE(connect_to_server(peer, SSL_OP_ALLOW_CLIENT_RENEGOTIATION));
    ASSERT_EQ(SSL_version(state.ssl), TLS1_2_VERSION);
    ASSERT_NO_FATAL_FAILURE(refuse::install(state.ssl));
    refuse::would_block = 1;
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    static_cast<void>(SSL_do_handshake(peer.ssl)); // its ClientHello leaves; the ServerHello awaited
    const bool renegotiated = peer.pump_until([&] { return SSL_renegotiate_pending(peer.ssl) == 0 || peer.failed != SSL_ERROR_NONE; });
    std::cout << "[ MEASURED ] session, the ServerHello refused once (" << OpenSSL_version(OPENSSL_VERSION)
              << "): " << (renegotiated && peer.failed == SSL_ERROR_NONE ? "renegotiated" : "NOT renegotiated") << "; session writes attempted "
              << refuse::attempts << ", refusals left " << refuse::would_block << ", disconnected " << state.disconnected
              << ", session in init " << SSL_in_init(state.ssl) << ", want write " << SSL_want_write(state.ssl) << '\n';
    ASSERT_EQ(refuse::would_block, 0) << "the case proves nothing: the session's read wrote nothing";
    ASSERT_TRUE(renegotiated) << "the renegotiation never completed: the session's answer never left";
    ASSERT_TRUE(peer.write("ping\n"));
    EXPECT_TRUE(peer.pump_until([&] { return peer.received == "pong\n"; })) << "the session's answer never arrived";
}

// TLS 1.3: a server that asks for the client's certificate after the handshake. The client's read answers its
// CertificateRequest with its Certificate and Finished.
TEST_F(TlsReadWantsWrite, AClientAnswersAPostHandshakeCertificateRequestItsSocketCouldNotTakeAtOnce) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport(), [](SSL *ssl) { SSL_set_post_handshake_auth(ssl, 1); }));
    ASSERT_EQ(SSL_version(client.transport().ssl_handle()), TLS1_3_VERSION);
    client.start();
    pump(20ms);
    ASSERT_NO_FATAL_FAILURE(refuse::install(client.transport().ssl_handle()));
    refuse::would_block = 1;
    SSL_set_verify(peer.ssl, SSL_VERIFY_PEER, [](int, X509_STORE_CTX *) { return 1; });
    // The client's Finished, as the peer reads it: the end of its answer.
    g_finished_read = 0;
    SSL_set_msg_callback(peer.ssl, [](int write_p, int, int content_type, const void *buf, std::size_t len, SSL *, void *) {
        if (!write_p && content_type == SSL3_RT_HANDSHAKE && len > 0 && static_cast<const unsigned char *>(buf)[0] == SSL3_MT_FINISHED)
            ++g_finished_read;
    });
    ASSERT_EQ(SSL_verify_client_post_handshake(peer.ssl), 1) << "the peer could not ask for the client's certificate";
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's CertificateRequest was not sent"; // alone; the answer awaited
    const bool answered = peer.pump_until([&] { return g_finished_read > 0 || peer.failed != SSL_ERROR_NONE; });
    std::cout << "[ MEASURED ] io<> client, its post-handshake Certificate refused once (" << OpenSSL_version(OPENSSL_VERSION)
              << "): " << (answered && peer.failed == SSL_ERROR_NONE ? "answered" : "NOT answered") << " within " << kBound.count()
              << " ms; writes attempted " << refuse::attempts << ", refusals left " << refuse::would_block << ", watching "
              << spell(client.watching()) << ", client want write " << SSL_want_write(client.transport().ssl_handle()) << ", peer failure "
              << peer.failed << ", disconnected " << client.disconnected << '\n';
    ASSERT_EQ(refuse::would_block, 0) << "the case proves nothing: the read wrote nothing";
    ASSERT_TRUE(answered) << "the client's Certificate never left";
    ASSERT_EQ(peer.failed, SSL_ERROR_NONE) << "the peer's read failed";
    ASSERT_TRUE(peer.write("ping\n"));
    EXPECT_TRUE(peer.pump_until([&] { return peer.received == "pong\n"; })) << "the client's answer never arrived: " << peer.received;
}

// TLS 1.3: a KeyUpdate the peer requests is answered by this side's next WRITE, never by its read. Measured: the read
// that takes the request and the data behind it writes nothing.
TEST_F(TlsReadWantsWrite, AKeyUpdateRequestIsAnsweredByTheNextWriteNotByTheRead) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    client.answer = false;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    ASSERT_EQ(SSL_version(client.transport().ssl_handle()), TLS1_3_VERSION);
    client.start();
    pump(20ms);
    ASSERT_NO_FATAL_FAILURE(refuse::install(client.transport().ssl_handle()));
    ASSERT_EQ(SSL_key_update(peer.ssl, SSL_KEY_UPDATE_REQUESTED), 1);
    ASSERT_TRUE(peer.write("ping\n")); // the request leaves with it
    ASSERT_TRUE(pump_while_not([&] { return client.pings == 1u; })) << "the client never read the data behind the request";
    pump(20ms);
    std::cout << "[ MEASURED ] KeyUpdate requested (" << OpenSSL_version(OPENSSL_VERSION) << "): the reads wrote " << refuse::attempts
              << " records\n";
    EXPECT_EQ(refuse::attempts, 0u) << "a read wrote: the KeyUpdate answer is the next write's";
    refuse::would_block = 1; // the answer and the data: refused once, written again by the io layer's write path
    client << "pong\n";
    EXPECT_TRUE(peer.pump_until([&] { return peer.received == "pong\n"; })) << "the client's write never arrived";
    EXPECT_GE(refuse::attempts, 2u) << "the write was not made again";
    EXPECT_EQ(client.disconnected, 0u);
}

// A server session drives its own handshake from its reads: its flight -- ServerHello to Finished -- is a read's write
// too, and the socket may not take it at once.
TEST_F(TlsReadWantsWrite, ASessionCompletesItsHandshakeWhenItsSocketCouldNotTakeItsFlightAtOnce) {
    state.refuse_first = 1;
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    ASSERT_NO_FATAL_FAILURE(start_server(0));
    ASSERT_EQ(peer.tcp.connect_v4("127.0.0.1", server_port), qb::io::SocketStatus::Done);
    ASSERT_NO_FATAL_FAILURE(peer.attach());
    int        theirs   = 0;
    const auto deadline = steady::now() + kBound;
    while ((theirs = peer.handshake_step()) == 0 && steady::now() < deadline) {
        qb::io::async::run(EVRUN_NOWAIT);
        std::this_thread::sleep_for(1ms);
    }
    std::cout << "[ MEASURED ] session, its handshake flight refused once (" << OpenSSL_version(OPENSSL_VERSION) << "): the peer's handshake "
              << (theirs == 1   ? "completed"
                  : theirs == 0 ? "NOT completed"
                                : "FAILED")
              << " within " << kBound.count() << " ms; session writes attempted " << refuse::attempts << ", refusals left "
              << refuse::would_block << ", disconnected " << state.disconnected << '\n';
    ASSERT_EQ(refuse::would_block, 0) << "the case proves nothing: the session wrote no flight";
    ASSERT_EQ(theirs, 1) << "the session's handshake flight never left";
    ASSERT_TRUE(peer.write("ping\n"));
    EXPECT_TRUE(peer.pump_until([&] { return peer.received == "pong\n"; })) << "the session's answer never arrived";
}

// The mirror: a write that waits for the PEER -- SSL_write() in a renegotiation the peer has not answered yet -- with the
// socket writable all along. Watching writability then wakes the loop on every pass until the peer answers; the write
// waits for readability, and the read that takes the peer's message makes it again.
TEST_F(TlsReadWantsWrite, AWriteThatWaitsForTheRenegotiationDoesNotWakeTheLoop) {
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1);
    ASSERT_TRUE(pump_while_not([&] { return SSL_in_init(client.transport().ssl_handle()) == 1; }))
        << "the client never answered the HelloRequest";
    pump(20ms);
    client << "data\n"; // OpenSSL must read the ServerHello before it writes anything
    const std::size_t events = events_in(kPasses);
    std::cout << "[ MEASURED ] a write waiting for the ServerHello (" << OpenSSL_version(OPENSSL_VERSION) << "): " << events << " events in "
              << kPasses << " loop passes, " << client.pending_writes << " pending_write, watching " << spell(client.watching()) << ", queued "
              << client.out().size() << '\n';
    ASSERT_GT(client.out().size(), 0u) << "the case proves nothing: the write did not wait";
    EXPECT_LE(events, kIdleEvents) << "the loop was woken while the write waited for the peer";
    EXPECT_TRUE(peer.pump_until([&] { return SSL_renegotiate_pending(peer.ssl) == 0 && peer.received == "data\n"; }))
        << "the write never completed: " << peer.received;
}

// ...and output queued past one TLS record: the write the read pass makes again takes one record (OpenSSL's partial
// writes), and the rest waits for writability again -- which the write that waited for the peer had stopped watching.
TEST_F(TlsReadWantsWrite, AWriteThatWaitedForTheRenegotiationDeliversEverythingQueued) {
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1);
    ASSERT_TRUE(pump_while_not([&] { return SSL_in_init(client.transport().ssl_handle()) == 1; }))
        << "the client never answered the HelloRequest";
    pump(20ms);
    const std::string bulk(kBulk, 'b');
    client << bulk; // four records and more: OpenSSL must read the ServerHello before it writes any
    pump(20ms);
    ASSERT_EQ(client.out().size(), bulk.size()) << "the case proves nothing: something was written before the renegotiation";
    const bool all = peer.pump_until([&] { return SSL_renegotiate_pending(peer.ssl) == 0 && peer.received.size() >= bulk.size(); });
    std::cout << "[ MEASURED ] " << bulk.size() << " octets queued while the write waited for the ServerHello ("
              << OpenSSL_version(OPENSSL_VERSION) << "): the peer read " << peer.received.size() << ", queued " << client.out().size()
              << ", watching " << spell(client.watching()) << '\n';
    EXPECT_TRUE(all) << "what the write left queued after the renegotiation was never written";
    EXPECT_EQ(peer.received, bulk);
}

// ...and a greeting a session queues before its handshake completed: it waits to read the client's Finished.
TEST_F(TlsReadWantsWrite, AGreetingQueuedBeforeTheHandshakeCompletedDoesNotWakeTheLoop) {
    state.greet = true;
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    ASSERT_NO_FATAL_FAILURE(start_server(0));
    ASSERT_EQ(peer.tcp.connect_v4("127.0.0.1", server_port), qb::io::SocketStatus::Done);
    ASSERT_NO_FATAL_FAILURE(peer.attach());
    ASSERT_EQ(peer.handshake_step(), 0); // the ClientHello leaves
    // the session answers it -- its flight has reached the peer --, and waits for the client's Finished
    wait_for([&] { return state.ssl != nullptr && readable_now(peer.tcp.native_handle()); });
    pump(20ms);
    ASSERT_NE(state.ssl, nullptr);
    ASSERT_TRUE(readable_now(peer.tcp.native_handle())) << "the case proves nothing: the session's flight never left";
    ASSERT_EQ(SSL_is_init_finished(state.ssl), 0) << "the case proves nothing: the session's handshake is over";
    const std::size_t events = events_in(kPasses);
    std::cout << "[ MEASURED ] a greeting waiting for the client's Finished (" << OpenSSL_version(OPENSSL_VERSION) << "): " << events
              << " events in " << kPasses << " loop passes, " << state.pending_writes << " pending_write\n";
    EXPECT_LE(events, kIdleEvents) << "the loop was woken while the greeting waited for the peer";
    int        theirs   = 0;
    const auto deadline = steady::now() + kBound;
    while ((theirs = peer.handshake_step()) == 0 && steady::now() < deadline) {
        qb::io::async::run(EVRUN_NOWAIT);
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_EQ(theirs, 1);
    EXPECT_TRUE(peer.pump_until([&] { return peer.received == "hello\n"; })) << "the greeting never arrived";
}

// ...and an object on output<> alone, started on a server-side socket whose handshake has not completed: its write
// drives the handshake and waits for the client's Finished.
TEST_F(TlsReadWantsWrite, AnOutputObjectWhoseWriteWaitsForThePeerDoesNotWakeTheLoop) {
    RawContext                 context{RawContext::role::client};
    RawPeer                    peer{context, RawContext::role::client};
    qb::io::tcp::ssl::listener tls_listener;
    tls_listener.init(qb::io::ssl::create_server_context(TLS_server_method(), qb::io::test::ssl_resource_path("cert.pem"),
                                                         qb::io::test::ssl_resource_path("key.pem")));
    ASSERT_EQ(tls_listener.listen_v4(0, "127.0.0.1"), 0);
    ASSERT_EQ(peer.tcp.connect_v4("127.0.0.1", tls_listener.local_endpoint().port()), qb::io::SocketStatus::Done);
    PushOutput output;
    ASSERT_EQ(tls_listener.accept(output.transport()), 0);
    ASSERT_NO_FATAL_FAILURE(peer.attach());
    ASSERT_EQ(peer.handshake_step(), 0); // the ClientHello leaves
    output.publish("hello\n");
    output.start(); // its write drives the server's handshake: the flight leaves, the client's Finished is awaited
    wait_for([&] { return readable_now(peer.tcp.native_handle()); }); // the flight has reached the peer
    pump(20ms);
    ASSERT_TRUE(readable_now(peer.tcp.native_handle())) << "the case proves nothing: the handshake flight never left";
    ASSERT_EQ(SSL_is_init_finished(output.transport().ssl_handle()), 0) << "the case proves nothing: the handshake is over";
    const std::size_t events = events_in(kPasses);
    std::cout << "[ MEASURED ] an output<> write waiting for the client's Finished (" << OpenSSL_version(OPENSSL_VERSION) << "): " << events
              << " events in " << kPasses << " loop passes, watching " << spell(output.watching()) << '\n';
    EXPECT_LE(events, kIdleEvents) << "the loop was woken while the write waited for the peer";
    int        theirs   = 0;
    const auto deadline = steady::now() + kBound;
    while ((theirs = peer.handshake_step()) == 0 && steady::now() < deadline) {
        qb::io::async::run(EVRUN_NOWAIT);
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_EQ(theirs, 1);
    EXPECT_TRUE(peer.pump_until([&] { return peer.received == "hello\n"; })) << "the output never arrived";
    EXPECT_EQ(output.disconnected, 0u);
    tls_listener.close();
}

// ...and the same object whose handshake flight the socket refuses once: that write waits for room in the socket, not
// for the peer -- watching readability for it would wait for ever, the peer waiting for the flight.
TEST_F(TlsReadWantsWrite, AnOutputObjectCompletesAHandshakeWhoseFlightItsSocketCouldNotTakeAtOnce) {
    RawContext                 context{RawContext::role::client};
    RawPeer                    peer{context, RawContext::role::client};
    qb::io::tcp::ssl::listener tls_listener;
    tls_listener.init(qb::io::ssl::create_server_context(TLS_server_method(), qb::io::test::ssl_resource_path("cert.pem"),
                                                         qb::io::test::ssl_resource_path("key.pem")));
    ASSERT_EQ(tls_listener.listen_v4(0, "127.0.0.1"), 0);
    ASSERT_EQ(peer.tcp.connect_v4("127.0.0.1", tls_listener.local_endpoint().port()), qb::io::SocketStatus::Done);
    PushOutput output;
    ASSERT_EQ(tls_listener.accept(output.transport()), 0);
    ASSERT_NO_FATAL_FAILURE(peer.attach());
    ASSERT_NO_FATAL_FAILURE(refuse::install(output.transport().ssl_handle()));
    refuse::would_block = 1;             // the flight its write drives
    ASSERT_EQ(peer.handshake_step(), 0); // the ClientHello leaves
    output.publish("hello\n");
    output.start();
    int        theirs   = 0;
    const auto deadline = steady::now() + kBound;
    while ((theirs = peer.handshake_step()) == 0 && steady::now() < deadline) {
        qb::io::async::run(EVRUN_NOWAIT);
        std::this_thread::sleep_for(1ms);
    }
    std::cout << "[ MEASURED ] an output<> handshake flight refused once (" << OpenSSL_version(OPENSSL_VERSION) << "): the peer's handshake "
              << (theirs == 1   ? "completed"
                  : theirs == 0 ? "NOT completed"
                                : "FAILED")
              << "; writes attempted " << refuse::attempts << ", refusals left " << refuse::would_block << ", watching "
              << spell(output.watching()) << '\n';
    ASSERT_EQ(refuse::would_block, 0) << "the case proves nothing: the write drove no flight";
    ASSERT_EQ(theirs, 1) << "the handshake flight never left";
    EXPECT_TRUE(peer.pump_until([&] { return peer.received == "hello\n"; })) << "the output never arrived";
    EXPECT_EQ(output.disconnected, 0u);
    tls_listener.close();
}

// ---- Huly QB-1283: a pending_write handler that throws on the TLS-only write paths ends its object ----------------
//
// The three places a TLS write that waits tells the object `on(pending_write)` -- output<>'s write that waits for the
// peer (`wait_read_for_write()`), io<>'s output queued while a renegotiation drives the read (`tls_read_drives()`),
// io<>'s write that took nothing while the first handshake waits for the peer (`tls_took_nothing()`) -- called it under
// `noexcept`: a throw terminated the process. Each now ends the object with `handler_error`, as every other frame does.

TEST_F(TlsReadWantsWrite, AnOutputObjectWhosePendingWriteThrowsWhileItsWriteWaitsForThePeerEnds) {
    RawContext                 context{RawContext::role::client};
    RawPeer                    peer{context, RawContext::role::client};
    qb::io::tcp::ssl::listener tls_listener;
    tls_listener.init(qb::io::ssl::create_server_context(TLS_server_method(), qb::io::test::ssl_resource_path("cert.pem"),
                                                         qb::io::test::ssl_resource_path("key.pem")));
    ASSERT_EQ(tls_listener.listen_v4(0, "127.0.0.1"), 0);
    ASSERT_EQ(peer.tcp.connect_v4("127.0.0.1", tls_listener.local_endpoint().port()), qb::io::SocketStatus::Done);
    PushOutput output;
    output.throw_in_pending_write = true;
    ASSERT_EQ(tls_listener.accept(output.transport()), 0);
    ASSERT_NO_FATAL_FAILURE(peer.attach());
    ASSERT_EQ(peer.handshake_step(), 0); // the ClientHello leaves
    output.publish("hello\n");
    output.start(); // its write drives the server's handshake and waits for the client's Finished
    EXPECT_TRUE(pump_while_not([&] { return output.disconnected == 1u; })) << "the output whose pending_write threw stayed open";
    EXPECT_EQ(output.pending_writes, 1u);
    EXPECT_EQ(output.reason, static_cast<int>(qb::io::async::event::disconnect_reason::handler_error));
    tls_listener.close();
}

TEST_F(TlsReadWantsWrite, AClientWhosePendingWriteThrowsWhileARenegotiationDrivesTheReadEnds) {
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1);
    ASSERT_TRUE(pump_while_not([&] { return SSL_in_init(client.transport().ssl_handle()) == 1; }))
        << "the client never answered the HelloRequest";
    pump(20ms);
    client.throw_in_pending_write = true;
    client << "data\n"; // queued while the renegotiation is under way: the read drives it
    EXPECT_TRUE(pump_while_not([&] { return client.disconnected == 1u; })) << "the client whose pending_write threw stayed open";
    EXPECT_EQ(client.pending_writes, 1u);
    EXPECT_EQ(client.reason, static_cast<int>(qb::io::async::event::disconnect_reason::handler_error));
}

TEST_F(TlsReadWantsWrite, ASessionWhosePendingWriteThrowsWhileItsGreetingWaitsForTheHandshakeEnds) {
    state.greet                  = true;
    state.throw_in_pending_write = true;
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    ASSERT_NO_FATAL_FAILURE(start_server(0));
    ASSERT_EQ(peer.tcp.connect_v4("127.0.0.1", server_port), qb::io::SocketStatus::Done);
    ASSERT_NO_FATAL_FAILURE(peer.attach());
    ASSERT_EQ(peer.handshake_step(), 0); // the ClientHello leaves; the session's greeting waits for the client's Finished
    EXPECT_TRUE(pump_while_not([&] { return state.disconnected == 1u; })) << "the session whose pending_write threw stayed open";
    EXPECT_EQ(state.pending_writes, 1u);
    EXPECT_EQ(state.reason, static_cast<int>(qb::io::async::event::disconnect_reason::handler_error));
}

// The stall, on a real socket: the ClientHello waits for room the peer makes only by reading; once it has read, the
// peer waits for the ClientHello and sends nothing -- readability never comes.
TEST_F(TlsReadWantsWrite, AClientAnswersARenegotiationOnceItsFullSocketDrains) {
    ASSERT_EQ(listener.set_optval(SOL_SOCKET, SO_RCVBUF, kPeerWindow), 0); // the peer's window, inherited at accept
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    ASSERT_NO_FATAL_FAILURE(fill_send_buffer(client));
    const std::size_t eos = client.eos; // the fill's: one per kFill published (more than one on XNU)
    ASSERT_NO_FATAL_FAILURE(refuse::install(client.transport().ssl_handle()));
    refuse::while_full = true; // the ClientHello: refused while the socket reports no room, until the peer reads
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent";
    SSL *const ssl = client.transport().ssl_handle();
    // the client reads it, and the socket refuses its ClientHello: waited for; then the window of what must not have
    // happened by then -- the connection ended
    wait_for([&] { return (SSL_in_init(ssl) == 1 && refuse::attempts >= 1u) || client.disconnected != 0u; });
    pump(50ms);
    std::cout << "[ MEASURED ] a real full send buffer (" << OpenSSL_version(OPENSSL_VERSION) << "): client in init " << SSL_in_init(ssl)
              << ", want write " << SSL_want_write(ssl) << ", watching " << spell(client.watching()) << ", disconnected " << client.disconnected
              << '\n';
    ASSERT_EQ(client.disconnected, 0u) << "the client ended the connection (system error " << client.system_error << ")";
    ASSERT_EQ(SSL_in_init(ssl), 1) << "the case proves nothing: the client did not answer the HelloRequest";
    ASSERT_GE(refuse::attempts, 1u) << "the case proves nothing: the read wrote no ClientHello";
    ASSERT_FALSE(writable_now(client.transport().native_handle())) << "the case proves nothing: the socket reports room";
    // The peer reads everything it was sent -- the socket can take the ClientHello again -- and waits for it.
    const bool renegotiated = peer.pump_until(
        [&] { return (peer.received.size() >= filled && SSL_renegotiate_pending(peer.ssl) == 0) || peer.failed != SSL_ERROR_NONE; });
    std::cout << "[ MEASURED ] ...the peer read " << peer.received.size()
              << " octets: " << (renegotiated && peer.failed == SSL_ERROR_NONE ? "renegotiated" : "NOT renegotiated") << " within "
              << kBound.count() << " ms, watching " << spell(client.watching()) << '\n';
    ASSERT_EQ(peer.received.size(), filled) << "the peer could not read what it was sent";
    ASSERT_TRUE(renegotiated) << "the ClientHello never left once the socket could take it";
    EXPECT_EQ(client.eos, eos) << "an eos for the writability that was the read's";
    ASSERT_TRUE(peer.write("ping\n"));
    EXPECT_TRUE(peer.pump_until([&] { return peer.received.size() == filled + 5; })) << "the client's answer never arrived";
}

// ...and with input queued behind the HelloRequest: OpenSSL reads none of it before the ClientHello leaves, so watching
// readability meanwhile dispatched the read again on every pass, for nothing, until the peer read.
TEST_F(TlsReadWantsWrite, AReadThatWaitsToWriteIntoAFullSocketDoesNotWakeTheLoopForInputQueued) {
    ASSERT_EQ(listener.set_optval(SOL_SOCKET, SO_RCVBUF, kPeerWindow), 0);
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    ASSERT_NO_FATAL_FAILURE(fill_send_buffer(client));
    ASSERT_NO_FATAL_FAILURE(refuse::install(client.transport().ssl_handle()));
    refuse::while_full = true; // the ClientHello: refused while the socket reports no room, until the peer reads
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent";
    ASSERT_TRUE(peer.write("ping\n")) << "the peer could not send behind its HelloRequest"; // queued behind it
    SSL *const ssl = client.transport().ssl_handle();
    // the read that meets the HelloRequest writes, refused: waited for; then the window of what must not have happened
    // by then -- the connection ended, the input behind the HelloRequest read
    wait_for([&] { return (SSL_in_init(ssl) == 1 && refuse::attempts >= 1u) || client.disconnected != 0u; });
    pump(50ms);
    ASSERT_EQ(client.disconnected, 0u) << "the client ended the connection (system error " << client.system_error << ")";
    ASSERT_EQ(SSL_in_init(ssl), 1) << "the case proves nothing: the client did not answer the HelloRequest";
    ASSERT_GE(refuse::attempts, 1u) << "the case proves nothing: the read wrote no ClientHello";
    ASSERT_FALSE(writable_now(client.transport().native_handle())) << "the case proves nothing: the socket reports room";
    ASSERT_EQ(client.pings, 0u) << "the case proves nothing: the input behind the HelloRequest was read";
    const std::size_t events = events_in(kPasses);
    std::cout << "[ MEASURED ] a read waiting to write into a full socket, input queued (" << OpenSSL_version(OPENSSL_VERSION)
              << "): " << events << " events in " << kPasses << " loop passes, watching " << spell(client.watching()) << '\n';
    EXPECT_LE(events, kIdleEvents) << "the loop was woken while the read waited for the socket to take its write";
    EXPECT_TRUE(peer.pump_until([&] { return peer.received.size() == filled + 5; })) << "the client's answer never arrived";
    EXPECT_EQ(client.pings, 1u);
}

// The same for an input<> object, filled through its own socket before it starts: it watches writability alone too.
TEST_F(TlsReadWantsWrite, AnInputObjectThatWaitsToWriteIntoAFullSocketDoesNotWakeTheLoopForInputQueued) {
    ASSERT_EQ(listener.set_optval(SOL_SOCKET, SO_RCVBUF, kPeerWindow), 0);
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingInput  input;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, input.transport()));
    qb::io::tcp::ssl::socket &socket = input.transport();
    ASSERT_NO_FATAL_FAILURE(fill_directly(socket));
    ASSERT_NO_FATAL_FAILURE(refuse::install(socket.ssl_handle()));
    refuse::while_full = true;
    input.switch_protocol<PingInput::Protocol>(input);
    input.start();
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent";
    ASSERT_TRUE(peer.write("ping\n")) << "the peer could not send behind its HelloRequest";
    // the read that meets the HelloRequest writes, refused -- waited for: the passes counted below ran in under a
    // millisecond, and a HelloRequest that arrived after them failed the precondition under them
    wait_for([&] { return refuse::attempts >= 1u || input.disconnected != 0u; });
    const std::size_t events = events_in(kPasses);
    std::cout << "[ MEASURED ] an input<> read waiting to write into a full socket, input queued (" << OpenSSL_version(OPENSSL_VERSION)
              << "): " << events << " events in " << kPasses << " loop passes, watching " << spell(input.watching()) << '\n';
    ASSERT_GE(refuse::attempts, 1u) << "the case proves nothing: the read wrote no ClientHello";
    ASSERT_EQ(input.pings, 0u) << "the case proves nothing: the input behind the HelloRequest was read";
    EXPECT_LE(events, kIdleEvents) << "the loop was woken while the read waited for the socket to take its write";
    EXPECT_TRUE(peer.pump_until([&] { return input.pings == 1u && peer.received.size() == filled; }))
        << "the input behind the HelloRequest was never read (the peer read " << peer.received.size() << ")";
    EXPECT_EQ(input.disconnected, 0u);
}

// ...whatever else asks for writability meanwhile: output queued before the HelloRequest, output published during the
// wait, an empty arm during the wait. Readability watched beside it dispatched the read on every pass, each making a
// write the full socket refused; the output and the arm wait for the handshake the read drives.
TEST_F(TlsReadWantsWrite, AReadThatWaitsToWriteBesideOutputQueuedBeforeDoesNotWakeTheLoop) {
    read_waits_while_writability_is_asked(
        "output queued before", [](PingClient &client) { client.publish(std::string(kBulk, 'b')); }, [](PingClient &) {});
}

TEST_F(TlsReadWantsWrite, AReadThatWaitsToWriteBesideOutputPublishedDuringTheWaitDoesNotWakeTheLoop) {
    read_waits_while_writability_is_asked(
        "output published during the wait", [](PingClient &) {}, [](PingClient &client) { client.publish(std::string("x\n")); });
}

TEST_F(TlsReadWantsWrite, AReadThatWaitsToWriteBesideAnEmptyArmDoesNotWakeTheLoop) {
    read_waits_while_writability_is_asked("an empty arm during the wait", [](PingClient &) {}, [](PingClient &client) { client.publish(); });
}

// ...and an empty arm made BEFORE the read waits -- writability watched with nothing queued when the read meets the
// HelloRequest: the arm is kept aside as the wait drops readability, and still earns its eos (watching
// writability alone had dropped it).
TEST_F(TlsReadWantsWrite, AReadThatWaitsToWriteBesideAnEmptyArmMadeBeforeDoesNotWakeTheLoop) {
    read_waits_while_writability_is_asked("an empty arm made before", [](PingClient &client) { client.publish(); }, [](PingClient &) {});
}

// ...and a stop() and a start() with output queued: start() arms writability alone, as the wait did.
TEST_F(TlsReadWantsWrite, AReadThatWaitsToWriteBesideOutputQueuedThroughARestartDoesNotWakeTheLoop) {
    read_waits_while_writability_is_asked(
        "output queued, the client stopped and started again", [](PingClient &client) { client.publish(std::string(kBulk, 'b')); },
        [](PingClient &client) {
            client.stop();
            client.start();
        });
}

// close_after_deliver() made while a read waits to write, nothing queued: the writability that comes is the end of the
// delivery -- its eos, and the close -- never the read's (the read pass is off once the protocol is done).
TEST_F(TlsReadWantsWrite, ACloseAfterDeliverMadeWhileAReadWaitsToWriteEarnsItsEos) {
    ASSERT_EQ(listener.set_optval(SOL_SOCKET, SO_RCVBUF, kPeerWindow), 0);
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    ASSERT_NO_FATAL_FAILURE(fill_send_buffer(client));
    ASSERT_NO_FATAL_FAILURE(refuse::install(client.transport().ssl_handle()));
    refuse::while_full = true;
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent";
    wait_for([&] { return refuse::attempts >= 1u && client.watching() == EV_WRITE; });
    ASSERT_GE(refuse::attempts, 1u) << "the case proves nothing: the read wrote no ClientHello";
    ASSERT_EQ(client.watching(), EV_WRITE) << "the case proves nothing: the read does not wait to write";
    const std::size_t eos = client.eos;
    client.close_after_deliver();
    const bool ended = peer.pump_until([&] { return client.disconnected != 0u; });
    std::cout << "[ MEASURED ] close_after_deliver() while a read waits to write (" << OpenSSL_version(OPENSSL_VERSION)
              << "): " << (ended ? "ended" : "NOT ended") << ", eos " << client.eos - eos << ", reason " << client.reason << ", system error "
              << client.system_error << '\n';
    EXPECT_TRUE(ended) << "the connection did not end once its delivery was done";
    EXPECT_EQ(client.eos, eos + 1) << "the end of the delivery earned no eos";
}

// Once the write a read waited for has left, the reads go on, output still queued or not: a write pass that leaves
// output queued watches readability again. TLS 1.3: the client's Certificate, refused while its socket is full, leaves
// with the client's next write, which goes on with its own output; the peer, which reads only the fill, then sends.
TEST_F(TlsReadWantsWrite, AReadThatWaitedToWriteReadsAgainWhileOutputWaits) {
    ASSERT_EQ(listener.set_optval(SOL_SOCKET, SO_RCVBUF, kPeerWindow), 0);
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    client.answer = false;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport(), [](SSL *ssl) { SSL_set_post_handshake_auth(ssl, 1); }));
    ASSERT_EQ(SSL_version(client.transport().ssl_handle()), TLS1_3_VERSION);
    client.start();
    pump(20ms);
    ASSERT_NO_FATAL_FAILURE(fill_send_buffer(client));
    ASSERT_NO_FATAL_FAILURE(refuse::install(client.transport().ssl_handle()));
    refuse::while_full = true;
    SSL_set_verify(peer.ssl, SSL_VERIFY_PEER, [](int, X509_STORE_CTX *) { return 1; });
    ASSERT_EQ(SSL_verify_client_post_handshake(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's CertificateRequest was not sent";
    wait_for([&] { return refuse::attempts >= 1u; }); // the client reads it; its Certificate waits for room
    ASSERT_GE(refuse::attempts, 1u) << "the case proves nothing: the read wrote no Certificate";
    // Output that leaves after the Certificate, more than one pass writes -- and more than the peer's receive buffer,
    // empty once it has read the fill, takes at once: on XNU, where the fill outgrew kFill, it outgrows the fill too.
    const std::size_t bulk = filled == kFill ? kBulk : kBulk + filled;
    client.publish(std::string(bulk, 'b'));
    // The peer reads the fill alone: room for the Certificate (measured on Linux: the output's first write pass then
    // took nothing, the socket full again -- the output waits whole).
    ASSERT_TRUE(peer.pump_until([&] { return peer.received.size() >= filled; })) << "the peer could not read the fill";
    pump(50ms);
    ASSERT_GT(client.out().size(), 0u) << "the case proves nothing: the output did not wait";
    ASSERT_TRUE(peer.write("ping\n"));
    const bool read = pump_while_not([&] { return client.pings == 1u; }, kBound);
    std::cout << "[ MEASURED ] a read that waited to write, output waiting (" << OpenSSL_version(OPENSSL_VERSION)
              << "): " << (read ? "the peer's data read" : "the peer's data NOT read") << " with " << client.out().size()
              << " octets queued, watching " << spell(client.watching()) << '\n';
    EXPECT_TRUE(read) << "the reads did not go on once the write they waited for had left";
    // ...and readability stays watched beside the output.
    EXPECT_EQ(client.watching(), EV_READ | EV_WRITE) << "output left queued without readability: " << spell(client.watching());
    EXPECT_TRUE(peer.pump_until([&] { return peer.received.size() == filled + bulk; })) << "the output never arrived whole";
    EXPECT_EQ(client.disconnected, 0u);
}

// A read whose RECEIVE failed once with a socket error the io layer tries again after (ENOBUFS): OpenSSL 3 keeps the
// session and does not say whether the error met a receive or the read's own handshake write, so the read waits for
// writability, as one that must write first. No handshake is under way: the writability that comes is a write pass, which
// leaves output queued -- more than the socket takes -- and must watch readability again beside it: the peer's data waits
// in the socket, and the peer reads none of the output until it is answered. OpenSSL 4 ends the session on that error.
TEST_F(TlsReadWantsWrite, AReadWhoseReceiveFailedOnceReadsAgainWhileOutputWaits) {
    ASSERT_EQ(listener.set_optval(SOL_SOCKET, SO_RCVBUF, kPeerWindow), 0);
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    client.answer = false;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    ASSERT_NO_FATAL_FAILURE(fill_send_buffer(client));
    const std::size_t bulk = filled == kFill ? kBulk : kBulk + filled;
    client.publish(std::string(bulk, 'b')); // queued behind the fill: the socket takes none of it now
    pump(20ms);
    ASSERT_GT(client.out().size(), 0u) << "the case proves nothing: the output did not wait";
    ASSERT_NO_FATAL_FAILURE(refuse::install_reads(client.transport().ssl_handle()));
    refuse::read_fail_with = ENOBUFS;
    ASSERT_TRUE(peer.write("ping\n"));
    ASSERT_TRUE(pump_while_not([&] { return refuse::read_fail_with == 0 || client.disconnected != 0u; }, kBound))
        << "the case proves nothing: the client never read";
    pump(20ms);
    if (OPENSSL_version_major() >= 4) {
        const bool ended = pump_while_not([&] { return client.disconnected != 0u; }, kBound);
        std::cout << "[ MEASURED ] a receive failed once with ENOBUFS, output waiting (" << OpenSSL_version(OPENSSL_VERSION)
                  << "): " << (ended ? "the session ended" : "the session went on") << " (system error " << client.system_error << ")\n";
        EXPECT_TRUE(ended) << "OpenSSL 4 ended the session on the receive's error: the connection went on";
        EXPECT_EQ(client.system_error, kSessionAborted) << "the session OpenSSL ended was not reported aborted";
        return;
    }
    ASSERT_EQ(client.disconnected, 0u) << "the connection ended on a receive's error OpenSSL lets the session go on after (system error "
                                       << client.system_error << ")";
    ASSERT_EQ(client.pings, 0u) << "the case proves nothing: the read that failed read the ping";
    ASSERT_EQ(client.watching(), EV_WRITE) << "the case proves nothing: the read does not wait for writability";
    // The peer reads the fill alone: room for part of the output, a write pass, the rest left queued.
    ASSERT_TRUE(peer.pump_until([&] { return peer.received.size() >= filled; })) << "the peer could not read the fill";
    const bool read = pump_while_not([&] { return client.pings == 1u; }, kBound);
    std::cout << "[ MEASURED ] a receive failed once with ENOBUFS, output waiting (" << OpenSSL_version(OPENSSL_VERSION)
              << "): " << (read ? "the peer's data read" : "the peer's data NOT read") << " with " << client.out().size()
              << " octets queued, watching " << spell(client.watching()) << '\n';
    ASSERT_GT(client.out().size(), 0u) << "the case proves nothing: the output did not wait";
    EXPECT_TRUE(read) << "the write pass that left output queued did not watch readability again";
    EXPECT_EQ(client.watching(), EV_READ | EV_WRITE) << "output left queued without readability: " << spell(client.watching());
    EXPECT_TRUE(peer.pump_until([&] { return peer.received.size() == filled + bulk; })) << "the output never arrived whole";
    EXPECT_EQ(client.disconnected, 0u);
}

// An empty arm (publish() with no operand) earns its eos after a read that waited to write and then took data: that
// write pass is the arm's, not the read's. TLS 1.3: the client's Certificate is refused once; the data queued behind the
// CertificateRequest ends the wait, and its handler makes the arm. The read that took the data leaves no mark:
// `read_wants_write()` says what the LAST read said, data included -- it was left raised by such a read until a
// component whose reading is suspended had to ask it later (io<>::tls_took_nothing(), Huly QB-1270).
TEST_F(TlsReadWantsWrite, AnEmptyArmAfterAReadThatWaitedToWriteEarnsItsEos) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    client.answer      = false;
    client.arm_on_ping = true;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport(), [](SSL *ssl) { SSL_set_post_handshake_auth(ssl, 1); }));
    client.start();
    pump(20ms);
    ASSERT_NO_FATAL_FAILURE(refuse::install(client.transport().ssl_handle()));
    refuse::would_block = 1;
    SSL_set_num_tickets(peer.ssl, 0); // no ticket after the client's Certificate: the read that took the data is the last
    SSL_set_verify(peer.ssl, SSL_VERIFY_PEER, [](int, X509_STORE_CTX *) { return 1; });
    ASSERT_EQ(SSL_verify_client_post_handshake(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's CertificateRequest was not sent";
    ASSERT_TRUE(peer.write("ping\n")); // queued behind it: the read that ends the wait takes it
    const std::size_t eos = client.eos;
    ASSERT_TRUE(peer.pump_until([&] { return client.pings == 1u; })) << "the data behind the CertificateRequest was never read";
    ASSERT_EQ(refuse::would_block, 0) << "the case proves nothing: the read wrote no Certificate";
    EXPECT_FALSE(client.marked_at_arm) << "the read that took the data left its mark raised: read_wants_write() is stale";
    EXPECT_TRUE(pump_while_not([&] { return client.eos == eos + 1; }, kBound)) << "the empty arm's eos never came";
    pump(20ms);
    EXPECT_EQ(client.eos, eos + 1) << "one empty arm, one eos";
    EXPECT_EQ(client.disconnected, 0u);
}

// ...and one made while the read waits for a full socket to take its write: the write pass is the read's and the arm's
// alike -- the renegotiation completes, and the eos comes, once.
TEST_F(TlsReadWantsWrite, AnEmptyArmMadeWhileAReadWaitsToWriteEarnsItsEos) {
    ASSERT_EQ(listener.set_optval(SOL_SOCKET, SO_RCVBUF, kPeerWindow), 0);
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    ASSERT_NO_FATAL_FAILURE(fill_send_buffer(client));
    ASSERT_NO_FATAL_FAILURE(refuse::install(client.transport().ssl_handle()));
    refuse::while_full = true;
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent";
    wait_for([&] { return refuse::attempts >= 1u && SSL_in_init(client.transport().ssl_handle()) == 1; });
    ASSERT_GE(refuse::attempts, 1u) << "the case proves nothing: the read wrote no ClientHello";
    ASSERT_EQ(SSL_in_init(client.transport().ssl_handle()), 1) << "the case proves nothing: the client did not answer the HelloRequest";
    const std::size_t eos = client.eos;
    client.publish(); // the empty arm, while the read waits
    const bool renegotiated = peer.pump_until(
        [&] { return (peer.received.size() >= filled && SSL_renegotiate_pending(peer.ssl) == 0) || peer.failed != SSL_ERROR_NONE; });
    pump(20ms);
    std::cout << "[ MEASURED ] an empty arm while a read waits to write (" << OpenSSL_version(OPENSSL_VERSION)
              << "): " << (renegotiated ? "renegotiated" : "NOT renegotiated") << ", eos " << client.eos - eos << '\n';
    EXPECT_TRUE(renegotiated) << "the ClientHello never left once the socket could take it";
    EXPECT_EQ(client.eos, eos + 1) << "the empty arm made during the wait was not answered by one eos";
    EXPECT_EQ(client.disconnected, 0u);
    // Answered once: a later wait to write -- a second renegotiation, its ClientHello refused once -- earns no eos.
    refuse::while_full  = false;
    refuse::would_block = 1;
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's second HelloRequest was not sent";
    EXPECT_TRUE(peer.pump_until([&] { return SSL_renegotiate_pending(peer.ssl) == 0 || peer.failed != SSL_ERROR_NONE; }))
        << "the second renegotiation never completed";
    ASSERT_EQ(refuse::would_block, 0) << "the case proves nothing: the second ClientHello was not refused";
    pump(20ms);
    EXPECT_EQ(client.eos, eos + 1) << "the read's writability earned an eos: the arm answered before was still kept";
}

// A client stopped and started again while its read waits to write keeps waiting for writability, not readability.
TEST_F(TlsReadWantsWrite, AClientStartedAgainWhileItsReadWaitsToWriteReadsAgainWhenItCan) {
    ASSERT_EQ(listener.set_optval(SOL_SOCKET, SO_RCVBUF, kPeerWindow), 0);
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    ASSERT_NO_FATAL_FAILURE(fill_send_buffer(client));
    ASSERT_NO_FATAL_FAILURE(refuse::install(client.transport().ssl_handle()));
    refuse::while_full = true;
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent";
    wait_for([&] { return refuse::attempts >= 1u; });
    ASSERT_GE(refuse::attempts, 1u) << "the case proves nothing: the read wrote no ClientHello";
    client.stop();
    pump(10ms);
    client.start();
    const bool renegotiated = peer.pump_until(
        [&] { return (peer.received.size() >= filled && SSL_renegotiate_pending(peer.ssl) == 0) || peer.failed != SSL_ERROR_NONE; });
    std::cout << "[ MEASURED ] a client started again while its read waits to write (" << OpenSSL_version(OPENSSL_VERSION)
              << "): " << (renegotiated ? "renegotiated" : "NOT renegotiated") << ", watching " << spell(client.watching()) << '\n';
    EXPECT_TRUE(renegotiated) << "the ClientHello never left once the socket could take it";
    ASSERT_TRUE(peer.write("ping\n"));
    EXPECT_TRUE(peer.pump_until([&] { return peer.received.size() == filled + 5; })) << "the client's answer never arrived";
    // The wait is over -- the reads that followed found nothing more to write --: started again, readability.
    client.stop();
    pump(10ms);
    client.start();
    EXPECT_EQ(client.watching(), EV_READ) << "a start() after the wait still waited for writability: " << spell(client.watching());
}

// ...and an empty arm made during that wait, then a stop() and a start(): the stop() dropped the arm, as it drops the
// watcher's writability -- a plain io object started again with nothing queued watches readability and never answers
// it --, so the read's writability after the start() earns no eos.
TEST_F(TlsReadWantsWrite, AnEmptyArmAStopDroppedDuringAReadsWaitEarnsNoEos) {
    ASSERT_EQ(listener.set_optval(SOL_SOCKET, SO_RCVBUF, kPeerWindow), 0);
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    ASSERT_NO_FATAL_FAILURE(fill_send_buffer(client));
    ASSERT_NO_FATAL_FAILURE(refuse::install(client.transport().ssl_handle()));
    refuse::while_full = true;
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent";
    wait_for([&] { return refuse::attempts >= 1u && SSL_in_init(client.transport().ssl_handle()) == 1; });
    ASSERT_GE(refuse::attempts, 1u) << "the case proves nothing: the read wrote no ClientHello";
    ASSERT_EQ(SSL_in_init(client.transport().ssl_handle()), 1) << "the case proves nothing: the client did not answer the HelloRequest";
    const std::size_t eos = client.eos;
    client.publish(); // the empty arm, while the read waits
    client.stop();    // ...dropped with the watcher's writability
    pump(10ms);
    client.start();
    ASSERT_EQ(client.watching(), EV_WRITE) << "the case proves nothing: the start() did not wait for writability";
    const bool renegotiated = peer.pump_until(
        [&] { return (peer.received.size() >= filled && SSL_renegotiate_pending(peer.ssl) == 0) || peer.failed != SSL_ERROR_NONE; });
    pump(20ms);
    std::cout << "[ MEASURED ] an empty arm a stop() dropped during a read's wait (" << OpenSSL_version(OPENSSL_VERSION)
              << "): " << (renegotiated ? "renegotiated" : "NOT renegotiated") << ", eos " << client.eos - eos << '\n';
    EXPECT_TRUE(renegotiated) << "the ClientHello never left once the socket could take it";
    EXPECT_EQ(client.eos, eos) << "the arm a stop() dropped earned an eos after the start()";
    EXPECT_EQ(client.disconnected, 0u);
}

// A socket error a call is made again after (ENOBUFS), met by a server's own handshake flight, which its first read
// drives: the handshake goes on where OpenSSL keeps it -- until 3.4 it ended the connection.
TEST_F(TlsReadWantsWrite, ASessionCompletesItsHandshakeWhoseFlightMetEnobufs) {
    state.fail_first = ENOBUFS;
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    ASSERT_NO_FATAL_FAILURE(start_server(0));
    ASSERT_EQ(peer.tcp.connect_v4("127.0.0.1", server_port), qb::io::SocketStatus::Done);
    ASSERT_NO_FATAL_FAILURE(peer.attach());
    int        theirs   = 0;
    const auto deadline = steady::now() + kBound;
    while ((theirs = peer.handshake_step()) == 0 && steady::now() < deadline) {
        qb::io::async::run(EVRUN_NOWAIT);
        std::this_thread::sleep_for(1ms);
    }
    std::cout << "[ MEASURED ] a session's handshake flight failed once with ENOBUFS (" << OpenSSL_version(OPENSSL_VERSION)
              << "): the peer's handshake "
              << (theirs == 1   ? "completed"
                  : theirs == 0 ? "NOT completed"
                                : "FAILED")
              << "; session writes attempted " << refuse::attempts << ", disconnected " << state.disconnected << " (system error "
              << state.system_error << ")\n";
    ASSERT_EQ(refuse::fail_with, 0) << "the case proves nothing: the session wrote no flight";
    ASSERT_EQ(theirs, 1) << "the session's handshake ended on a socket error OpenSSL lets it go on after";
    ASSERT_TRUE(peer.write("ping\n"));
    EXPECT_TRUE(peer.pump_until([&] { return peer.received == "pong\n"; })) << "the session's answer never arrived";
}

// ...and a client's ClientHello, driven by hand through handshake_status() as the connectors drive it: the step answers
// 0 and handshake_wants_write() true, where it answered -1.
TEST_F(TlsReadWantsWrite, AClientHandshakeWhoseClientHelloMetEnobufsCompletes) {
    RawContext               context{RawContext::role::server};
    RawPeer                  peer{context, RawContext::role::server};
    qb::io::tcp::ssl::socket client;
    client.set_insecure();
    const int ret = client.n_connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
    ASSERT_TRUE(ret == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno()));
    ASSERT_EQ(listener.accept(peer.tcp), qb::io::SocketStatus::Done);
    ASSERT_NO_FATAL_FAILURE(peer.attach());
    ASSERT_TRUE(qb::io::ssl::attach_socket(client.ssl_handle(), client.native_handle()));
    ASSERT_NO_FATAL_FAILURE(refuse::install(client.ssl_handle()));
    refuse::fail_with = ENOBUFS;
    int        ours = 0, theirs = 0, refusals = 0;
    const auto deadline = steady::now() + kBound;
    while (steady::now() < deadline) {
        ours = client.handshake_status();
        if (ours < 0)
            break;
        if (ours == 0 && refuse::fail_with == 0 && refusals == 0) {
            ++refusals;
            EXPECT_EQ(refuse::attempts, 1u) << "the error met another write than the handshake's first";
            EXPECT_EQ(SSL_get_state(client.ssl_handle()), TLS_ST_CW_CLNT_HELLO) << "the error met another write than the ClientHello";
            EXPECT_TRUE(client.handshake_wants_write()) << "a step kept on a socket error waits for writability";
        }
        theirs = peer.handshake_step();
        if (ours == 1 && theirs == 1)
            break;
        std::this_thread::sleep_for(1ms);
    }
    std::cout << "[ MEASURED ] a ClientHello failed once with ENOBUFS (" << OpenSSL_version(OPENSSL_VERSION) << "): ours " << ours
              << ", theirs " << theirs << '\n';
    ASSERT_EQ(refuse::fail_with, 0) << "the case proves nothing: the client wrote no ClientHello";
    EXPECT_EQ(ours, 1) << "the client's handshake ended on a socket error OpenSSL lets it go on after";
    EXPECT_EQ(theirs, 1);
    client.close();
}

// A write that waits for the peer while close_after_deliver() drains: readability, not writability, until the peer
// answers -- the drain's own path arms writability again when it does. TLS 1.2: the client renegotiates, the session's
// read answers its ClientHello and waits for the client's Finished, and the session's output then waits for it too.
TEST_F(TlsReadWantsWrite, ADrainingSessionWhoseWriteWaitsForThePeerDoesNotWakeTheLoop) {
    RawContext context{RawContext::role::client, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::client};
    ASSERT_NO_FATAL_FAILURE(connect_to_server(peer, SSL_OP_ALLOW_CLIENT_RENEGOTIATION));
    auto session = server->sessions().begin()->second;
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    static_cast<void>(SSL_do_handshake(peer.ssl)); // the ClientHello leaves
    ASSERT_TRUE(pump_while_not([&] { return SSL_in_init(state.ssl) == 1; })) << "the session never answered the ClientHello";
    pump(20ms); // the session's flight is out; it waits for the client's Finished, which the peer does not send yet
    session->publish(std::string(kBulk, 's'));
    session->close_after_deliver();
    const std::size_t events = events_in(kPasses);
    std::cout << "[ MEASURED ] a draining session's write waiting for the client's Finished (" << OpenSSL_version(OPENSSL_VERSION)
              << "): " << events << " events in " << kPasses << " loop passes, queued " << session->out().size() << '\n';
    ASSERT_EQ(session->out().size(), kBulk) << "the case proves nothing: the session wrote before the renegotiation completed";
    EXPECT_LE(events, kIdleEvents) << "the loop was woken while the write waited for the peer";
    EXPECT_TRUE(peer.pump_until([&] { return peer.received.size() == kBulk; })) << "the session's output never arrived";
    EXPECT_EQ(SSL_renegotiate_pending(peer.ssl), 0);
}

// ready_to_read() while the read waits to write leaves it waiting for writability: readability watched would mark the
// read's write pass as asked for -- an eos nobody asked for.
TEST_F(TlsReadWantsWrite, AReadyToReadWhileTheReadWaitsToWriteChangesNothing) {
    ASSERT_EQ(listener.set_optval(SOL_SOCKET, SO_RCVBUF, kPeerWindow), 0);
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    ASSERT_NO_FATAL_FAILURE(fill_send_buffer(client));
    ASSERT_NO_FATAL_FAILURE(refuse::install(client.transport().ssl_handle()));
    refuse::while_full = true;
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent";
    wait_for([&] { return refuse::attempts >= 1u; });
    ASSERT_GE(refuse::attempts, 1u) << "the case proves nothing: the read wrote no ClientHello";
    const std::size_t eos = client.eos;
    client.ready_to_read();
    const bool renegotiated = peer.pump_until(
        [&] { return (peer.received.size() >= filled && SSL_renegotiate_pending(peer.ssl) == 0) || peer.failed != SSL_ERROR_NONE; });
    pump(20ms);
    EXPECT_TRUE(renegotiated) << "the ClientHello never left once the socket could take it";
    EXPECT_EQ(client.eos, eos) << "an eos nobody asked for: the writability was the read's";
}

// ...and so does a suspension of reading asked and ended during that wait (`pause_reading()`, `resume_reading()`):
// with readability back in what is watched, the writability that comes would be taken for an empty arm's -- answered
// by an eos nobody asked for, the read never made again, the ClientHello never sent.
TEST_F(TlsReadWantsWrite, AResumeOfTheReadingWhileTheReadWaitsToWriteChangesNothing) {
    ASSERT_EQ(listener.set_optval(SOL_SOCKET, SO_RCVBUF, kPeerWindow), 0);
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    ASSERT_NO_FATAL_FAILURE(fill_send_buffer(client));
    ASSERT_NO_FATAL_FAILURE(refuse::install(client.transport().ssl_handle()));
    refuse::while_full = true;
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent";
    wait_for([&] { return refuse::attempts >= 1u && client.watching() == EV_WRITE; });
    ASSERT_GE(refuse::attempts, 1u) << "the case proves nothing: the read wrote no ClientHello";
    ASSERT_EQ(spell(client.watching()), "EV_WRITE") << "the case proves nothing: the read does not wait to write";
    const std::size_t eos = client.eos;
    client.pause_reading();
    client.resume_reading();
    EXPECT_FALSE(client.reading_paused());
    EXPECT_EQ(spell(client.watching()), "EV_WRITE") << "the resume watched readability while the read waits to write";
    const bool renegotiated = peer.pump_until(
        [&] { return (peer.received.size() >= filled && SSL_renegotiate_pending(peer.ssl) == 0) || peer.failed != SSL_ERROR_NONE; });
    pump(20ms);
    EXPECT_TRUE(renegotiated) << "the ClientHello never left once the socket could take it";
    EXPECT_EQ(client.eos, eos) << "an eos nobody asked for: the writability was the read's";
    EXPECT_EQ(spell(client.watching()), "EV_READ") << "the read made again, the client reads as before the suspension";
}

// An input<> object started again while its read waits to write keeps waiting for writability.
TEST_F(TlsReadWantsWrite, AnInputObjectStartedAgainWhileItsReadWaitsToWriteReadsAgainWhenItCan) {
    ASSERT_EQ(listener.set_optval(SOL_SOCKET, SO_RCVBUF, kPeerWindow), 0);
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingInput  input;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, input.transport()));
    qb::io::tcp::ssl::socket &socket = input.transport();
    ASSERT_NO_FATAL_FAILURE(fill_directly(socket));
    ASSERT_NO_FATAL_FAILURE(refuse::install(socket.ssl_handle()));
    refuse::while_full = true;
    input.switch_protocol<PingInput::Protocol>(input);
    input.start();
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent";
    wait_for([&] { return refuse::attempts >= 1u; });
    ASSERT_GE(refuse::attempts, 1u) << "the case proves nothing: the read wrote no ClientHello";
    input.stop();
    pump(10ms);
    input.start();
    const bool renegotiated = peer.pump_until(
        [&] { return (peer.received.size() >= filled && SSL_renegotiate_pending(peer.ssl) == 0) || peer.failed != SSL_ERROR_NONE; });
    EXPECT_TRUE(renegotiated) << "the ClientHello never left once the socket could take it";
    ASSERT_TRUE(peer.write("ping\n"));
    EXPECT_TRUE(peer.pump_until([&] { return input.pings == 1u; })) << "the data after the renegotiation was never read";
}

// A TLS 1.2 server may send application data behind its HelloRequest, and OpenSSL takes it during the renegotiation from
// SSL_read() alone. The client's answer to the first record waits for the handshake its read drives: an SSL_write() made
// then drove the handshake too, met the second record, and the connection ended.
TEST_F(TlsReadWantsWrite, AClientAnswersDataItsServerSentBehindAHelloRequest) {
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent";
    ASSERT_TRUE(peer.write("ping\n")) << "the peer could not send behind its HelloRequest";
    ASSERT_TRUE(peer.write("ping\n"));
    const bool done = peer.pump_until([&] {
        return (peer.received == "pong\npong\n" && SSL_renegotiate_pending(peer.ssl) == 0) || peer.failed != SSL_ERROR_NONE
               || client.disconnected != 0u;
    });
    pump(20ms);
    std::cout << "[ MEASURED ] two records behind a HelloRequest (" << OpenSSL_version(OPENSSL_VERSION) << "): " << (done ? "" : "NOT ")
              << "done; pings " << client.pings << ", answered during the renegotiation " << client.answered_in_handshake << ", the peer read "
              << peer.received.size() << ", peer failure " << peer.failed << ", disconnected " << client.disconnected << " (reason "
              << client.reason << ", system error " << client.system_error << "), renegotiation pending " << SSL_renegotiate_pending(peer.ssl)
              << '\n';
    ASSERT_GE(client.answered_in_handshake, 1u) << "the case proves nothing: no answer was queued during the renegotiation";
    EXPECT_EQ(client.disconnected, 0u) << "the connection ended during the renegotiation";
    EXPECT_EQ(peer.failed, SSL_ERROR_NONE);
    EXPECT_EQ(peer.received, "pong\npong\n") << "the answers never arrived";
    EXPECT_EQ(SSL_renegotiate_pending(peer.ssl), 0) << "the renegotiation never completed";
}

namespace tls_read_wants_write_test {
/// Whether the wrapper went in front of the socket BIO when the handshake started.
bool g_installed_at_start = false;

/// At the start of a handshake: the wrapper in front of the socket BIO, its next write failed once with ENOBUFS.
void
fail_the_client_hello(SSL const *ssl, int where, int) {
    if ((where & SSL_CB_HANDSHAKE_START) == 0 || g_installed_at_start)
        return;
    g_installed_at_start = true;
    refuse::install(const_cast<SSL *>(ssl));
    refuse::fail_with = ENOBUFS;
}
} // namespace tls_read_wants_write_test

// A blocking connect() has no pass to make a handshake step again: a socket error its ClientHello meets fails it, as it
// did before 3.4 -- never a success with the handshake unfinished.
TEST_F(TlsReadWantsWrite, ABlockingConnectWhoseClientHelloMetEnobufsFails) {
    SSL_CTX *const ctx = SSL_CTX_new(TLS_client_method());
    ASSERT_NE(ctx, nullptr);
    SSL *const ssl = SSL_new(ctx);
    SSL_CTX_free(ctx); // the SSL object holds its own reference
    ASSERT_NE(ssl, nullptr);
    g_installed_at_start = false;
    SSL_set_info_callback(ssl, &fail_the_client_hello);
    qb::io::tcp::ssl::socket client;
    client.init(ssl);
    client.set_insecure();
    // The server end accepted and closed at once -- the listener blocks until the client's TCP connect, which comes
    // before its handshake --: a handshake that met no error ends on the close and never waits for a ServerHello.
    std::thread server([this] {
        qb::io::tcp::socket accepted;
        static_cast<void>(listener.accept(accepted));
        accepted.close();
    });
    const int   ret = client.connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
    server.join();
    std::cout << "[ MEASURED ] a blocking connect whose ClientHello failed with ENOBUFS (" << OpenSSL_version(OPENSSL_VERSION) << "): connect "
              << ret << ", handshake complete " << client.handshake_complete() << '\n';
    ASSERT_TRUE(g_installed_at_start) << "the case proves nothing: no handshake started";
    ASSERT_EQ(refuse::fail_with, 0) << "the case proves nothing: the ClientHello met no error";
    EXPECT_EQ(ret, -1) << "a blocking connect answered success with its handshake unfinished";
    EXPECT_FALSE(client.handshake_complete());
    client.close();
}

// A HelloRequest that comes while OpenSSL holds an application record it could not write whole, two records of data
// behind it, the client answering each: the record, the answers and the renegotiation all get through. OpenSSL decides
// when the renegotiation starts behind a pending write; the io object writes no record of its own meanwhile.
TEST_F(TlsReadWantsWrite, ARenegotiationBehindAHalfWrittenRecordCompletes) {
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    SSL *const ssl = client.transport().ssl_handle();
    ASSERT_NO_FATAL_FAILURE(refuse::install(ssl));
    refuse::half_once        = 1;
    const std::string record = std::string(1000, 'x') + "\n";
    client.publish(record);
    wait_for([&] { return refuse::hold && SSL_want_write(ssl) == 1; });
    ASSERT_TRUE(refuse::hold) << "the case proves nothing: no record was taken in half";
    ASSERT_EQ(SSL_want_write(ssl), 1) << "the case proves nothing: OpenSSL holds no record";
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent";
    ASSERT_TRUE(peer.write("ping\n")) << "the peer could not send behind its HelloRequest";
    ASSERT_TRUE(peer.write("ping\n"));
    // The client reads what it can while its record waits (the wrapper refuses a socket that has room: the object is
    // dispatched on every pass meanwhile, the test's doing) -- waited for; then the window of what must not have
    // happened by then: the connection ended, the renegotiation begun behind the held record.
    wait_for([&] { return (client.pings == 2u && SSL_renegotiate_pending(ssl) == 1) || client.disconnected != 0u; });
    pump(50ms);
    std::cout << "[ MEASURED ] a HelloRequest behind a half-written record (" << OpenSSL_version(OPENSSL_VERSION) << "): pings " << client.pings
              << ", in init " << SSL_in_init(ssl) << ", renegotiation pending " << SSL_renegotiate_pending(ssl) << ", state "
              << SSL_state_string_long(ssl) << ", disconnected " << client.disconnected << '\n';
    ASSERT_EQ(client.disconnected, 0u) << "the connection ended while the record was held";
    ASSERT_EQ(client.pings, 2u) << "the case proves nothing: the data behind the HelloRequest was not read";
    ASSERT_EQ(SSL_renegotiate_pending(ssl), 1) << "the case proves nothing: the client did not take the HelloRequest";
    ASSERT_EQ(SSL_in_init(ssl), 0) << "the case proves nothing: OpenSSL started the renegotiation behind the held record";
    refuse::hold               = false;
    const std::string expected = record + "pong\npong\n";
    const bool        done     = peer.pump_until([&] {
        return (peer.received == expected && SSL_renegotiate_pending(peer.ssl) == 0) || peer.failed != SSL_ERROR_NONE
               || client.disconnected != 0u;
    });
    pump(20ms);
    std::cout << "[ MEASURED ] ...then " << (done ? "" : "NOT ") << "done: the peer read " << peer.received.size() << " of " << expected.size()
              << ", peer failure " << peer.failed << ", disconnected " << client.disconnected << " (reason " << client.reason
              << ", system error " << client.system_error << "), renegotiation pending " << SSL_renegotiate_pending(peer.ssl) << '\n';
    EXPECT_EQ(client.disconnected, 0u) << "the connection ended";
    EXPECT_EQ(peer.failed, SSL_ERROR_NONE);
    EXPECT_EQ(peer.received, expected) << "the record or the answers did not arrive";
    EXPECT_EQ(SSL_renegotiate_pending(peer.ssl), 0) << "the renegotiation never completed";
    // One read followed the record OpenSSL held; the writes after it make none.
    const std::size_t eofs = client.eofs;
    for (int i = 0; i < 5; ++i) {
        client.publish(std::string("x\n"));
        ASSERT_TRUE(peer.pump_until([&] { return peer.received.size() == expected.size() + 2 * (i + 1); })) << "a write never arrived";
    }
    pump(20ms);
    EXPECT_EQ(client.eofs, eofs) << "the writes after the held record made reads";
}

// ...and the same record held after a socket error a write is made again after (ENOBUFS, every write meeting it until
// the case clears it): once the record leaves, a read starts the renegotiation. OpenSSL 4 ends the session on such an
// error an application write meets -- reported aborted (part 3), what the case then asserts.
TEST_F(TlsReadWantsWrite, ARenegotiationBehindARecordHeldAfterEnobufsCompletes) {
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    SSL *const ssl = client.transport().ssl_handle();
    ASSERT_NO_FATAL_FAILURE(refuse::install(ssl));
    refuse::half_once        = 1;
    refuse::hold_with        = ENOBUFS;
    const std::string record = std::string(1000, 'x') + "\n";
    client.publish(record);
    // the record taken in half, and held on the error -- on which OpenSSL 4 ends the session --: waited for; then the
    // window of what must not have happened where OpenSSL keeps it: the connection ended
    wait_for([&] { return refuse::hold && (OPENSSL_version_major() < 4 || client.disconnected != 0u); });
    pump(20ms);
    ASSERT_TRUE(refuse::hold) << "the case proves nothing: no record was taken in half";
    if (OPENSSL_version_major() >= 4) {
        std::cout << "[ MEASURED ] a record held after ENOBUFS (" << OpenSSL_version(OPENSSL_VERSION) << "): disconnected "
                  << client.disconnected << " (system error " << client.system_error << ")\n";
        EXPECT_EQ(client.disconnected, 1u) << "OpenSSL 4 ended the session on the write's error: the connection goes on";
        EXPECT_EQ(client.system_error, kSessionAborted) << "the session OpenSSL ended was not reported aborted";
        return;
    }
    ASSERT_EQ(client.disconnected, 0u) << "the connection ended on an error OpenSSL lets the session go on after";
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent";
    ASSERT_TRUE(peer.write("ping\n")) << "the peer could not send behind its HelloRequest";
    ASSERT_TRUE(peer.write("ping\n"));
    // every write pass meets the error meanwhile: the object is dispatched on every pass, the test's doing. What the
    // client must have read is waited for; then the window of what must not have happened by then.
    wait_for([&] { return (client.pings == 2u && SSL_renegotiate_pending(ssl) == 1) || client.disconnected != 0u; });
    pump(50ms);
    std::cout << "[ MEASURED ] a HelloRequest behind a record held after ENOBUFS (" << OpenSSL_version(OPENSSL_VERSION) << "): pings "
              << client.pings << ", in init " << SSL_in_init(ssl) << ", renegotiation pending " << SSL_renegotiate_pending(ssl)
              << ", disconnected " << client.disconnected << '\n';
    ASSERT_EQ(client.disconnected, 0u) << "the connection ended while the record was held";
    ASSERT_EQ(client.pings, 2u) << "the case proves nothing: the data behind the HelloRequest was not read";
    ASSERT_EQ(SSL_renegotiate_pending(ssl), 1) << "the case proves nothing: the client did not take the HelloRequest";
    ASSERT_EQ(SSL_in_init(ssl), 0) << "the case proves nothing: OpenSSL started the renegotiation behind the held record";
    refuse::hold               = false;
    const std::string expected = record + "pong\npong\n";
    const bool        done     = peer.pump_until([&] {
        return (peer.received == expected && SSL_renegotiate_pending(peer.ssl) == 0) || peer.failed != SSL_ERROR_NONE
               || client.disconnected != 0u;
    });
    pump(20ms);
    std::cout << "[ MEASURED ] ...then " << (done ? "" : "NOT ") << "done: the peer read " << peer.received.size() << " of " << expected.size()
              << ", renegotiation pending " << SSL_renegotiate_pending(peer.ssl) << ", disconnected " << client.disconnected << '\n';
    EXPECT_EQ(client.disconnected, 0u) << "the connection ended";
    EXPECT_EQ(peer.received, expected) << "the record or the answers did not arrive";
    EXPECT_EQ(SSL_renegotiate_pending(peer.ssl), 0) << "the renegotiation never completed";
}

// The junction with QB-86 (a read cap below a record; what the record leaves inside the session is read through FED
// dispatches, `feed_held_input()`). Under a cap of kCap octets, a record of 2 x kCap is read by two reads that each fill
// the cap: the second, and the read after it, come from fed events -- no readiness of the socket announces octets the
// session holds. The read after them meets the HelloRequest behind that record and must write first into a full socket.
namespace tls_read_wants_write_test {
constexpr std::size_t kCap = 1024;

/// kCap lines of two octets: one record of 2 x kCap the peer writes in one SSL_write().
std::string
two_caps_of_lines() {
    std::string lines;
    for (std::size_t i = 0; i < kCap; ++i)
        lines += "a\n";
    return lines;
}

/// Pumps the peer's reads until `done()` or the bound, one loop pass between two reads: the most events a pass dispatched.
template <typename Pred>
std::size_t
most_events_a_pass(RawPeer &peer, Pred &&done, bool &held) {
    std::size_t most     = 0;
    const auto  deadline = steady::now() + kBound;
    while (!(held = done()) && steady::now() < deadline) {
        const std::size_t events = events_in(1);
        most                     = events > most ? events : most;
        peer.read_once();
        std::this_thread::sleep_for(1ms);
    }
    return most;
}
} // namespace tls_read_wants_write_test

// (a) The read that meets the HelloRequest is reached through a fed event, and must write first: writability alone is
// armed, as after a read the socket's readiness dispatched. (c) That read answered "wants write": it filled nothing, so
// nothing is fed after it -- the loop is not woken while the full socket waits. (b) A stop() and a start(), then a
// ready_to_read(), during that wait keep writability alone: start() feeds held input only to a watcher that reads, and the
// session holds none -- OpenSSL hands out what a record left before it reads the next one. (d) Once the peer reads, the
// renegotiation completes and the data behind it is read, a bounded number of dispatches in every pass.
TEST_F(TlsReadWantsWrite, AReadReachedThroughHeldInputThatMustWriteFirstWaitsForWritability) {
    ASSERT_EQ(listener.set_optval(SOL_SOCKET, SO_RCVBUF, kPeerWindow), 0);
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    client.answer = false;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.set_max_read_buffer_size(kCap);
    client.start();
    pump(20ms);
    ASSERT_NO_FATAL_FAILURE(fill_send_buffer(client));
    ASSERT_NO_FATAL_FAILURE(refuse::install(client.transport().ssl_handle()));
    refuse::while_full = true;
    ASSERT_TRUE(peer.write(two_caps_of_lines()));
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent";
    ASSERT_TRUE(peer.write("ping\n"));
    SSL *const ssl = client.transport().ssl_handle();
    // The record is read in its pieces and the read after them meets the HelloRequest and writes, refused: waited for
    // -- 50 ms were given, and the macOS CI once took longer. Then the window of what must not have
    // happened by then: the connection ended.
    wait_for([&] { return (refuse::attempts >= 1u && SSL_in_init(ssl) == 1) || client.disconnected != 0u; });
    pump(50ms);
    ASSERT_EQ(client.disconnected, 0u) << "the client ended the connection (system error " << client.system_error << ")";
    ASSERT_GE(refuse::attempts, 1u) << "the case proves nothing: the read wrote no ClientHello";
    ASSERT_EQ(SSL_in_init(ssl), 1) << "the case proves nothing: the client did not answer the HelloRequest";
    ASSERT_EQ(SSL_pending(ssl), 0) << "OpenSSL holds input while its read must write first";
    EXPECT_EQ(client.watching(), EV_WRITE) << "the fed read that must write first did not arm writability alone: " << spell(client.watching());
    const std::size_t waiting = events_in(kPasses);
    client.stop();
    pump(10ms);
    client.start();
    const bool restarted = client.watching() == EV_WRITE;
    client.ready_to_read();
    const std::size_t after = events_in(kPasses);
    std::cout << "[ MEASURED ] a read reached through held input that must write first (" << OpenSSL_version(OPENSSL_VERSION)
              << "): " << waiting << " events in " << kPasses << " passes, " << after << " after a stop, a start and a "
              << "ready_to_read(), watching " << spell(client.watching()) << '\n';
    EXPECT_LE(waiting, kIdleEvents) << "the loop was woken while the read waited for the socket to take its write";
    EXPECT_TRUE(restarted) << "a start() during the wait did not wait for writability alone";
    EXPECT_EQ(client.watching(), EV_WRITE) << "ready_to_read() during the wait changed what the watcher waits for";
    EXPECT_LE(after, kIdleEvents) << "the loop was woken after a start() during the wait";
    bool              done = false;
    const std::size_t most = most_events_a_pass(
        peer,
        [&] {
            return (client.pings == 1u && SSL_renegotiate_pending(peer.ssl) == 0) || peer.failed != SSL_ERROR_NONE || client.disconnected != 0u;
        },
        done);
    std::cout << "[ MEASURED ] ...then " << (done ? "" : "NOT ") << "done: at most " << most << " events in a pass, pings " << client.pings
              << ", renegotiation pending " << SSL_renegotiate_pending(peer.ssl) << '\n';
    EXPECT_TRUE(done) << "the renegotiation or the data behind it never got through";
    EXPECT_EQ(client.disconnected, 0u);
    EXPECT_LE(most, 2 * kCap / kCap + 2) << "a pass dispatched the session more often than the record's pieces";
}

// (d) and (e): the same cap, the data behind the HelloRequest answered -- the answers wait for the handshake the reads
// drive (a write would drive it too and meet the next record), the reads come in pieces through fed dispatches, and the
// answers leave once the handshake completes; a bounded number of dispatches in every pass.
TEST_F(TlsReadWantsWrite, AnswersHeldBackByARenegotiationLeaveWhenTheReadsInPiecesCompleteIt) {
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.set_max_read_buffer_size(kCap);
    client.start();
    pump(20ms);
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent";
    ASSERT_TRUE(peer.write("ping\n" + two_caps_of_lines()));
    ASSERT_TRUE(peer.write("ping\n"));
    bool              done = false;
    const std::size_t most = most_events_a_pass(
        peer,
        [&] {
            return (peer.received == "pong\npong\n" && SSL_renegotiate_pending(peer.ssl) == 0) || peer.failed != SSL_ERROR_NONE
                   || client.disconnected != 0u;
        },
        done);
    std::cout << "[ MEASURED ] answers held back by a renegotiation, reads in pieces (" << OpenSSL_version(OPENSSL_VERSION)
              << "): " << (done ? "" : "NOT ") << "done, at most " << most << " events in a pass, pings " << client.pings
              << ", answered during the renegotiation " << client.answered_in_handshake << ", the peer read " << peer.received.size()
              << ", disconnected " << client.disconnected << '\n';
    ASSERT_GE(client.answered_in_handshake, 1u) << "the case proves nothing: no answer was queued during the renegotiation";
    EXPECT_TRUE(done) << "the answers or the renegotiation never got through";
    EXPECT_EQ(client.disconnected, 0u);
    EXPECT_EQ(peer.received, "pong\npong\n");
    EXPECT_LE(most, 2 * kCap / kCap + 3) << "a pass dispatched the session more often than the record's pieces";
}

// ---- under a suspension of reading (`pause_reading()`, Huly QB-1270) ------------------------------------------------
// A suspended object hands no message to its protocol and watches no readability for the application. What OpenSSL
// itself has to read goes on, and what such a read brings of the application's is retained for the resume.

// A renegotiation the reading had answered when it is suspended needs the peer's flight: readability stays watched until it
// completes, then no more, and the application's octets those reads bring wait for the resume.
TEST_F(TlsReadWantsWrite, ARenegotiationUnderWayAtASuspensionCompletesAndItsDataWaitsForTheResume) {
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    renegotiation_under_way_at_a_suspension(client, peer, "io<> client suspended, a renegotiation under way", [] {});
    EXPECT_TRUE(peer.pump_until([&] { return peer.received == "pong\n"; })) << "the client's answer never arrived: " << peer.received;
}

// ...and an input<> object, the other base that reads.
TEST_F(TlsReadWantsWrite, AnInputObjectCompletesARenegotiationUnderWayAtItsSuspension) {
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingInput  input;
    input.switch_protocol<PingInput::Protocol>(input);
    renegotiation_under_way_at_a_suspension(input, peer, "input<> object suspended, a renegotiation under way", [] {});
}

// ...and when the socket had refused that read's own write: writability alone is watched, which is also what a
// suspended object watches for an empty arm -- the transport says which (`read_wants_write()`), the read is made again
// when the write leaves, and no eos is earned.
TEST_F(TlsReadWantsWrite, AReadThatWaitsToWriteAtASuspensionIsMadeAgainWhenItsWriteLeaves) {
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    renegotiation_under_way_at_a_suspension(client, peer, "io<> client suspended, the ClientHello refused once (try again)",
                                            [] { refuse::would_block = 1; });
    EXPECT_TRUE(peer.pump_until([&] { return peer.received == "pong\n"; })) << "the client's answer never arrived: " << peer.received;
}

// A renegotiation the peer asks for under a suspension is not under way: its request waits for the resume with the data
// behind it, a readiness the loop still held for the socket included.
TEST_F(TlsReadWantsWrite, ARenegotiationAskedForUnderASuspensionWaitsForTheResume) {
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    renegotiation_asked_for_under_a_suspension(client, peer);
    EXPECT_TRUE(peer.pump_until([&] { return peer.received == "pong\n"; })) << "the client's answer never arrived: " << peer.received;
}

TEST_F(TlsReadWantsWrite, AnInputObjectLeavesARenegotiationAskedForUnderItsSuspensionToTheResume) {
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingInput  input;
    input.switch_protocol<PingInput::Protocol>(input);
    renegotiation_asked_for_under_a_suspension(input, peer);
}

// ...and with no handshake under way: a read whose receive failed once (ENOBUFS) waits for writability, and the reading
// is suspended meanwhile. That writability is the read's, asked for by nobody: no eos. An arm made after it earns its own.
// The read is the loop's, or the program's own, found by the start or by the resume.
TEST_F(TlsReadWantsWrite, AReadWhoseReceiveFailedOnceBeforeASuspensionEarnsNoEos) {
    for (const std::string_view found : {"by its own pass", "at the start", "at the resume"}) {
        SCOPED_TRACE(found);
        RawContext context{RawContext::role::server};
        RawPeer    peer{context, RawContext::role::server};
        PingClient client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
        ASSERT_NO_FATAL_FAILURE(refuse::install_reads(client.transport().ssl_handle()));
        if (found != "at the start") {
            client.start();
            pump(20ms);
        }
        if (found == "at the resume") {
            client.pause_reading();
            pump(20ms);
        }
        const std::size_t eos  = client.eos;
        refuse::read_fail_with = ENOBUFS;
        ASSERT_TRUE(peer.write("ping\n"));
        if (found == "by its own pass") {
            for (int pass = 0; pass < 2000 && refuse::read_fail_with != 0 && client.disconnected == 0u; ++pass) { // no pass after that read
                qb::io::async::run(EVRUN_NOWAIT);
                std::this_thread::sleep_for(1ms);
            }
        } else {
            char octet = 0;
            EXPECT_EQ(client.transport().read(&octet, 1), -1);
        }
        ASSERT_EQ(refuse::read_fail_with, 0) << "the case proves nothing: nothing read";
        if (OPENSSL_version_major() >= 4) // it ends the session on that error
            return;
        if (found == "at the start")
            client.start();
        if (found == "at the resume")
            client.resume_reading();
        ASSERT_EQ(client.disconnected, 0u);
        ASSERT_EQ(spell(client.watching()), "EV_WRITE") << "the case proves nothing: the read does not wait for writability";
        client.pause_reading();
        pump(50ms);
        EXPECT_EQ(client.eos, eos) << "an eos nobody asked for: the writability was the read's";
        EXPECT_EQ(client.pings, 0u) << "a suspended client was handed a message";
        EXPECT_EQ(spell(client.watching()), "nothing") << "a suspended client watches its socket";
        client.ready_to_write();
        EXPECT_TRUE(peer.pump_until([&] { return client.eos > eos; })) << "an arm made after that read did not earn its eos";
        pump(50ms);
        EXPECT_EQ(client.eos, eos + 1) << "the arm earned more than its eos";
        EXPECT_EQ(spell(client.watching()), "nothing") << "a suspended client watches its socket";
        client.resume_reading();
        EXPECT_TRUE(peer.pump_until([&] { return peer.received == "pong\n" && client.eos >= eos + 2; }))
            << "the ping was never answered after the resume";
        pump(20ms);
        client.pause_reading();
        pump(20ms);
        const std::size_t asked = client.eos;
        client.ready_to_write();
        client.ready_to_write(); // asked twice before its pass: one eos, and nothing kept for a later one
        EXPECT_TRUE(peer.pump_until([&] { return client.eos > asked; })) << "the two arms earned no eos";
        pump(20ms);
        EXPECT_EQ(client.eos, asked + 1);
        client.resume_reading();
        refuse::read_fail_with = ENOBUFS;
        ASSERT_TRUE(peer.write("ping\n"));
        EXPECT_TRUE(peer.pump_until([&] { return peer.received == "pong\npong\n"; })) << "the second ping was never answered";
        EXPECT_TRUE(peer.pump_until([&] { return client.eos >= asked + 2; })) << "the second answer earned no eos";
        pump(20ms);
        EXPECT_EQ(refuse::read_fail_with, 0) << "the case proves nothing: no read failed after the arm";
        EXPECT_EQ(client.eos, asked + 2) << "an eos beside the answer's own: the arm's mark outlived it";
        EXPECT_EQ(client.disconnected, 0u);
    }
}

// An arm made under a suspension while a handshake the program began itself waits for the peer: the arm earns its eos, and
// readability is watched from there, for the handshake alone, until it is over. A readiness dispatched there does the same.
TEST_F(TlsReadWantsWrite, AnArmOrAReadinessUnderASuspensionWatchesAHandshakeTheProgramBegan) {
    for (const bool armed : {true, false}) {
        SCOPED_TRACE(armed ? "an arm" : "a readiness");
        RawContext context{RawContext::role::server, TLS1_2_VERSION};
        RawPeer    peer{context, RawContext::role::server};
        PingClient client;
        ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
        client.start();
        pump(20ms);
        client.pause_reading();
        pump(20ms);
        SSL_set_options(peer.ssl, SSL_OP_ALLOW_CLIENT_RENEGOTIATION);
        SSL *const ssl = client.transport().ssl_handle();
        ASSERT_EQ(SSL_renegotiate(ssl), 1);
        ERR_clear_error();
        static_cast<void>(SSL_do_handshake(ssl)); // its ClientHello, on the SSL object itself
        ASSERT_EQ(SSL_in_init(ssl), 1) << "the case proves nothing: no handshake is under way";
        ASSERT_EQ(spell(client.watching()), "nothing") << "the case proves nothing: the handshake is watched already";
        const std::size_t eos = client.eos;
        if (armed)
            client.ready_to_write();
        else
            client.feed_readiness();
        const bool done = peer.pump_until([&] { return SSL_in_init(ssl) == 0 || client.disconnected != 0u; });
        pump(20ms);
        EXPECT_TRUE(done) << "nothing read the peer's answer";
        EXPECT_EQ(client.disconnected, 0u);
        EXPECT_EQ(client.eos, eos + (armed ? 1 : 0));
        EXPECT_EQ(spell(client.watching()), "nothing") << "the handshake over, a suspended client still watches its socket";
    }
}

// ...and an input<> object: a readiness makes the reads of such a handshake go on, for the handshake alone.
TEST_F(TlsReadWantsWrite, AReadinessUnderAnInputObjectsSuspensionWatchesAHandshakeTheProgramBegan) {
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingInput  input;
    input.switch_protocol<PingInput::Protocol>(input);
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, input.transport()));
    input.start();
    pump(20ms);
    input.pause_reading();
    pump(20ms);
    SSL_set_options(peer.ssl, SSL_OP_ALLOW_CLIENT_RENEGOTIATION);
    SSL *const ssl = input.transport().ssl_handle();
    ASSERT_EQ(SSL_renegotiate(ssl), 1);
    ERR_clear_error();
    static_cast<void>(SSL_do_handshake(ssl)); // its ClientHello, on the SSL object itself
    ASSERT_EQ(SSL_in_init(ssl), 1) << "the case proves nothing: no handshake is under way";
    ASSERT_EQ(spell(input.watching()), "nothing") << "the case proves nothing: the handshake is watched already";
    input.feed_readiness();
    EXPECT_TRUE(peer.pump_until([&] { return SSL_in_init(ssl) == 0 || input.disconnected != 0u; })) << "nothing read the peer's answer";
    pump(20ms);
    EXPECT_EQ(input.disconnected, 0u);
    EXPECT_EQ(spell(input.watching()), "nothing") << "the handshake over, a suspended object still watches its socket";
}

// ...whose read had failed once and waited for writability when it was suspended: that writability reads nothing, and the
// socket is watched no more -- with the peer's octets in it, it would be dispatched on every pass until the resume.
TEST_F(TlsReadWantsWrite, AnInputObjectWhoseReceiveFailedOnceBeforeASuspensionWatchesNothing) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    PingInput  input;
    input.switch_protocol<PingInput::Protocol>(input);
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, input.transport()));
    ASSERT_NO_FATAL_FAILURE(refuse::install_reads(input.transport().ssl_handle()));
    input.start();
    pump(20ms);
    refuse::read_fail_with = ENOBUFS;
    ASSERT_TRUE(peer.write("ping\n"));
    for (int pass = 0; pass < 2000 && refuse::read_fail_with != 0 && input.disconnected == 0u; ++pass) { // no pass after that read
        qb::io::async::run(EVRUN_NOWAIT);
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_EQ(refuse::read_fail_with, 0) << "the case proves nothing: nothing read";
    if (OPENSSL_version_major() >= 4) // it ends the session on that error
        return;
    ASSERT_EQ(input.disconnected, 0u);
    ASSERT_EQ(spell(input.watching()), "EV_WRITE") << "the case proves nothing: the read does not wait for writability";
    input.pause_reading();
    pump(50ms);
    EXPECT_EQ(input.pings, 0u) << "a suspended object was handed a message";
    EXPECT_EQ(spell(input.watching()), "nothing") << "a suspended object watches its socket";
    input.resume_reading();
    EXPECT_TRUE(pump_while_not([&] { return input.pings == 1u || input.disconnected != 0u; })) << "the ping was never read after the resume";
    EXPECT_EQ(input.disconnected, 0u);
}

// OpenSSL holds a record it could not write whole, the client takes its server's HelloRequest meanwhile, and is then
// suspended. The write that sends the record makes a read follow (`tls_held_flushed()`), which starts the renegotiation:
// the application's read, so it waits for the resume -- a resume made while the client was stopped, for its start().
TEST_F(TlsReadWantsWrite, ARenegotiationBehindAHeldRecordWaitsForTheResumeOfASuspendedClient) {
    for (const bool stopped : {false, true}) {
        SCOPED_TRACE(stopped ? "resumed while stopped" : "resumed");
        RawContext        context{RawContext::role::server, TLS1_2_VERSION};
        RawPeer           peer{context, RawContext::role::server};
        PingClient        client;
        const std::string record = std::string(1000, 'x') + "\n";
        ASSERT_NO_FATAL_FAILURE(suspended_behind_a_held_record(client, peer, record));
        SSL *const ssl = client.transport().ssl_handle();
        ASSERT_TRUE(peer.pump_until([&] { return peer.received == record || client.disconnected != 0u; }));
        pump(50ms);
        EXPECT_EQ(client.disconnected, 0u);
        EXPECT_EQ(SSL_in_init(ssl), 0) << "a suspended client read once its record had left";
        EXPECT_EQ(SSL_renegotiate_pending(peer.ssl), 1);
        EXPECT_EQ(spell(client.watching()), "nothing") << "a suspended client watches its socket";
        if (stopped)
            client.stop();
        client.resume_reading();
        if (stopped)
            client.start();
        // Nothing has arrived since the HelloRequest: the read is the one the record's write left due.
        const bool done = peer.pump_until([&] { return SSL_renegotiate_pending(peer.ssl) == 0 || client.disconnected != 0u; });
        std::cout << "[ MEASURED ] a renegotiation behind a held record, the client suspended (" << OpenSSL_version(OPENSSL_VERSION)
                  << "): " << (done ? "" : "NOT ") << "done after the resume, disconnected " << client.disconnected << ", peer failure "
                  << peer.failed << '\n';
        EXPECT_TRUE(done) << "the resume did not make the read the held record's write had left due";
        EXPECT_TRUE(pump_while_not([&] { return SSL_in_init(ssl) == 0 || client.disconnected != 0u; }));
        ASSERT_TRUE(peer.write("ping\n"));
        EXPECT_TRUE(peer.pump_until([&] { return peer.received == record + "pong\n"; })) << "the ping was never answered after the resume";
        EXPECT_EQ(client.pings, 1u);
        EXPECT_EQ(client.disconnected, 0u);
        // That read was due once: a suspension that holds nothing asks for none.
        ASSERT_NO_FATAL_FAILURE(refuse::install_reads(ssl));
        client.pause_reading();
        client.resume_reading();
        pump(20ms);
        EXPECT_EQ(refuse::read_attempts, 0u) << "the read a record's write had left due was made again";
    }
}

// What a TLS connection leaves of its reading ends with it: a record OpenSSL held, the read its write had left due. The next
// connection of the same object reads when it has something to read.
TEST_F(TlsReadWantsWrite, WhatAConnectionLeavesOfItsReadingEndsWithIt) {
    enum class ended { by_its_disconnect, by_reset_io_state, by_reset_for_reconnect };
    for (const bool flushed : {true, false}) {
        for (const ended how : {ended::by_its_disconnect, ended::by_reset_io_state, ended::by_reset_for_reconnect}) {
            SCOPED_TRACE(std::string(flushed ? "a read due" : "a record held") + ", ended " + std::to_string(static_cast<int>(how)));
            RawContext context{RawContext::role::server, TLS1_2_VERSION};
            PingClient client;
            {
                RawPeer           peer{context, RawContext::role::server};
                const std::string record = std::string(1000, 'x') + "\n";
                ASSERT_NO_FATAL_FAILURE(suspended_behind_a_held_record(client, peer, record));
                if (flushed) {
                    ASSERT_TRUE(peer.pump_until([&] { return peer.received == record || client.disconnected != 0u; }));
                }
                ASSERT_EQ(client.disconnected, 0u);
                switch (how) {
                    case ended::by_its_disconnect:
                        client.disconnect();
                        wait_for([&] { return client.disconnected != 0u; });
                        ASSERT_EQ(client.disconnected, 1u);
                        break;
                    case ended::by_reset_io_state:
                        client.stop();
                        client.transport().close();
                        client.reset_state();
                        break;
                    case ended::by_reset_for_reconnect:
                        client.stop();
                        client.transport().close();
                        client.reset_connection();
                        static_cast<void>(client.switch_protocol<PingClient::Protocol>(client));
                        break;
                }
                client.out().reset(); // the dead connection's
            }
            RawPeer peer{context, RawContext::role::server};
            ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
            ASSERT_NO_FATAL_FAILURE(refuse::install_reads(client.transport().ssl_handle()));
            client.start();
            pump(20ms);
            EXPECT_EQ(refuse::read_attempts, 0u) << "a start made the read the connection before it had left due";
            client.publish(std::string("hello\n"));
            EXPECT_TRUE(peer.pump_until([&] { return peer.received == "hello\n"; }));
            EXPECT_EQ(refuse::read_attempts, 0u) << "a write was followed by the read a record of the connection before it asked for";
            ASSERT_TRUE(peer.write("ping\n"));
            EXPECT_TRUE(peer.pump_until([&] { return peer.received == "hello\npong\n"; })) << "the next connection does not read";
        }
    }
}

// Whatever a suspended client writes, records OpenSSL holds included, it reads nothing: a peer that sends as it is answered
// keeps its octets in the socket, not in a buffer nobody empties, and the resume reads them all.
TEST_F(TlsReadWantsWrite, ASuspendedClientWhoseRecordsWereHeldReadsNothing) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    SSL *const ssl = client.transport().ssl_handle();
    ASSERT_NO_FATAL_FAILURE(refuse::install(ssl));
    client.pause_reading();
    const std::size_t read = client.bytes_read();
    const std::string record(1000, 'x');
    std::string       expected;
    constexpr int     kAnswers = 8;
    for (int answer = 0; answer < kAnswers; ++answer) {
        SCOPED_TRACE(answer);
        ASSERT_TRUE(peer.write("ping\n"));
        refuse::half_once = 1;
        client.publish(record);
        wait_for([&] { return refuse::hold && SSL_want_write(ssl) == 1; });
        ASSERT_TRUE(refuse::hold && SSL_want_write(ssl) == 1) << "the case proves nothing: OpenSSL holds no record";
        refuse::hold = false;
        expected += record;
        ASSERT_TRUE(peer.pump_until([&] { return peer.received.size() >= expected.size() || client.disconnected != 0u; }));
        pump(5ms);
        ASSERT_EQ(client.bytes_read(), read) << "a suspended client read once a record OpenSSL held had left";
        ASSERT_EQ(spell(client.watching()), "nothing");
    }
    EXPECT_EQ(client.pings, 0u) << "a suspended client was handed a message";
    client.resume_reading();
    EXPECT_TRUE(peer.pump_until([&] { return client.pings == static_cast<std::size_t>(kAnswers); })) << "what waited was never read";
    EXPECT_EQ(client.disconnected, 0u);
}

// Output a suspended client queues with a renegotiation waiting behind it starts it -- OpenSSL does at its next write --:
// from there it is under way, its reads are made, and the output leaves behind it, under the suspension.
TEST_F(TlsReadWantsWrite, OutputOfASuspendedClientDrivesTheRenegotiationAHeldRecordHadLeftWaiting) {
    RawContext        context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer           peer{context, RawContext::role::server};
    PingClient        client;
    const std::string record = std::string(1000, 'x') + "\n";
    ASSERT_NO_FATAL_FAILURE(suspended_behind_a_held_record(client, peer, record));
    SSL *const ssl = client.transport().ssl_handle();
    ASSERT_TRUE(peer.pump_until([&] { return peer.received == record || client.disconnected != 0u; }));
    pump(20ms);
    client.publish(std::string("more\n"));
    EXPECT_TRUE(peer.pump_until([&] {
        return (peer.received == record + "more\n" && SSL_renegotiate_pending(peer.ssl) == 0) || client.disconnected != 0u;
    })) << "the output of a suspended client never left: "
        << peer.received.size();
    EXPECT_TRUE(pump_while_not([&] { return SSL_in_init(ssl) == 0 || client.disconnected != 0u; }));
    pump(20ms);
    EXPECT_EQ(client.disconnected, 0u);
    EXPECT_TRUE(client.reading_paused());
    EXPECT_EQ(spell(client.watching()), "nothing") << "the handshake over, a suspended client still watches its socket";
    ASSERT_TRUE(peer.write("ping\n"));
    pump(50ms);
    EXPECT_EQ(client.pings, 0u) << "a suspended client was handed a message";
    client.resume_reading();
    EXPECT_TRUE(peer.pump_until([&] { return peer.received == record + "more\npong\n"; }));
    EXPECT_EQ(client.pings, 1u);
}

// A suspended client stopped and started again while its read waits to write: the start arms writability alone, as it
// does for a client that reads -- the read's own wait comes before the suspension --, the renegotiation completes once
// the socket takes the write, and the client is still suspended: nothing is delivered until the resume.
TEST_F(TlsReadWantsWrite, ASuspendedClientStartedAgainWhileItsReadWaitsToWriteWaitsForWritability) {
    ASSERT_EQ(listener.set_optval(SOL_SOCKET, SO_RCVBUF, kPeerWindow), 0);
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.start();
    pump(20ms);
    ASSERT_NO_FATAL_FAILURE(fill_send_buffer(client));
    ASSERT_NO_FATAL_FAILURE(refuse::install(client.transport().ssl_handle()));
    refuse::while_full = true;
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent";
    wait_for([&] { return refuse::attempts >= 1u && client.watching() == EV_WRITE; });
    ASSERT_GE(refuse::attempts, 1u) << "the case proves nothing: the read wrote no ClientHello";
    ASSERT_EQ(spell(client.watching()), "EV_WRITE") << "the case proves nothing: the read does not wait to write";
    const std::size_t eos = client.eos;
    client.pause_reading();
    client.stop();
    pump(10ms);
    client.start();
    EXPECT_TRUE(client.reading_paused()) << "a start lifted a suspension it had not made";
    EXPECT_EQ(spell(client.watching()), "EV_WRITE") << "a suspended client started again did not wait for its read's write";
    const bool renegotiated = peer.pump_until([&] {
        return (peer.received.size() >= filled && SSL_renegotiate_pending(peer.ssl) == 0) || peer.failed != SSL_ERROR_NONE
               || client.disconnected != 0u;
    });
    pump(20ms);
    EXPECT_TRUE(renegotiated) << "the ClientHello of a suspended client started again never left";
    EXPECT_EQ(client.disconnected, 0u);
    EXPECT_EQ(client.eos, eos) << "an eos nobody asked for: the writability was the read's";
    ASSERT_TRUE(peer.write("ping\n"));
    pump(50ms);
    EXPECT_EQ(client.pings, 0u) << "a suspended client was handed a message";
    client.resume_reading();
    EXPECT_TRUE(peer.pump_until([&] { return client.pings == 1u; })) << "what came under the suspension was never read";
}

// What such reads bring of the application's is retained up to the read cap: a read that finds no room under it ends
// the connection, as it does for an object that reads -- the cap bounds what a suspension holds, never the socket.
TEST_F(TlsReadWantsWrite, AHandshakeReadUnderASuspensionThatFindsNoRoomUnderTheReadCapEndsTheConnection) {
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    PingClient client;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client.transport()));
    client.set_max_read_buffer_size(kCap);
    client.start();
    pump(20ms);
    SSL *const ssl = client.transport().ssl_handle();
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1) << "the peer's HelloRequest was not sent";
    wait_for([&] { return SSL_in_init(ssl) == 1 || client.disconnected != 0u; }); // the client has answered it
    ASSERT_EQ(SSL_in_init(ssl), 1) << "the case proves nothing: no renegotiation is under way";
    client.pause_reading();
    ASSERT_TRUE(peer.write(two_caps_of_lines())) << "the peer could not send behind its HelloRequest"; // one record of 2 x kCap
    // The read the handshake needs fills the buffer to its cap: waited for; then the window of what must not have happened
    // by then -- the connection ended, a message handed over.
    wait_for([&] { return (client.in().size() == kCap && SSL_in_init(ssl) == 1) || client.disconnected != 0u; });
    pump(20ms);
    ASSERT_EQ(client.disconnected, 0u) << "the read that filled the buffer ended the connection (reason " << client.reason << ")";
    ASSERT_EQ(client.in().size(), kCap) << "the case proves nothing: the buffer is not at its cap";
    ASSERT_EQ(SSL_in_init(ssl), 1) << "the case proves nothing: no renegotiation is under way";
    EXPECT_EQ(client.pings, 0u);
    // The peer's flight arrives: the read it asks for has no room.
    const bool ended = peer.pump_until([&] { return client.disconnected != 0u; });
    std::cout << "[ MEASURED ] a handshake read under a suspension with no room under the cap (" << OpenSSL_version(OPENSSL_VERSION)
              << "): disconnected " << client.disconnected << " (reason " << client.reason << "), pings " << client.pings << '\n';
    EXPECT_TRUE(ended) << "a suspended client at its read cap neither read nor ended";
    EXPECT_EQ(client.disconnected, 1u);
    EXPECT_EQ(client.reason, -3) << "not the reason of a read refused under the cap";
    EXPECT_EQ(client.pings, 0u) << "a suspended client was handed a message";
}

// Output a write pass leaves queued under a suspension watches writability alone -- here after a greeting queued
// before the handshake completed, whose write waited for the peer: `write_wants_read()` is still raised from it (a
// write that succeeds does not lower it), and must not read as "the transport needs to read".
TEST_F(TlsReadWantsWrite, OutputLeftQueuedUnderASuspensionWatchesWritabilityAlone) {
    state.greet   = true;
    state.suspend = true;
    RawContext context{RawContext::role::client};
    RawPeer    peer{context, RawContext::role::client};
    ASSERT_NO_FATAL_FAILURE(connect_to_server(peer, 0));
    ASSERT_TRUE(peer.pump_until([&] { return peer.received == "hello\n"; }))
        << "the greeting of a session suspended at its acceptance never arrived: " << peer.received;
    ASSERT_EQ(server->session_count(), 1u);
    const auto session = server->sessions().begin()->second;
    ASSERT_TRUE(session->reading_paused());
    pump(20ms);
    ASSERT_EQ(spell(session->watching()), "nothing") << "the handshake over and the greeting sent, a suspended session watches its socket";
    // More than four records: OpenSSL writes one a call, so the first write pass leaves output queued.
    const std::string bulk = std::string(kBulk - 1, 'b') + "\n";
    *session << bulk;
    qb::io::async::run(EVRUN_NOWAIT); // one write pass
    ASSERT_GT(session->out().size(), 0u) << "the case proves nothing: one write pass took the output whole";
    EXPECT_EQ(spell(session->watching()), "EV_WRITE") << "output left queued watched readability under a suspension";
    ASSERT_TRUE(peer.write("ping\n"));
    const std::string expected = "hello\n" + bulk;
    EXPECT_TRUE(peer.pump_until([&] { return peer.received.size() >= expected.size() || state.disconnected != 0u; }))
        << "the output of a suspended session never arrived whole: " << peer.received.size() << " of " << expected.size();
    pump(20ms);
    EXPECT_EQ(peer.received, expected);
    EXPECT_EQ(state.pings, 0u) << "a suspended session was handed a message";
    EXPECT_EQ(state.disconnected, 0u);
    EXPECT_EQ(spell(session->watching()), "nothing") << "the output delivered, a suspended session watches its socket";
    session->resume_reading();
    EXPECT_TRUE(peer.pump_until([&] { return peer.received == expected + "pong\n"; })) << "the ping was never answered after the resume";
    EXPECT_EQ(state.pings, 1u);
}

// ---- A client derived from destructible_in_handlers, destroyed in a handler a TLS place of the io dispatch ran ----------
// Each place reads the client after the handler -- the dispatch's event after a renegotiation the read drives, after a
// write its first handshake holds; the input TLS holds after the slice a resume asked for --: a use-after-free under
// AddressSanitizer before the client could say it may be destroyed there (the TCP places: tcp/destroyed-in-handler.cpp).

namespace tls_read_wants_write_test {
/// What a destroyed client's handlers saw: kept by the case, which outlives the client.
struct Seen {
    std::size_t messages       = 0;
    std::size_t pending_writes = 0;
    std::size_t eofs           = 0;
    std::size_t handshakes     = 0;
    std::size_t disconnected   = 0;
};

/// A standalone TLS client derived from `destructible_in_handlers<DoomedClient>`: a hook may destroy it -- the
/// `unique_ptr` that owns it --, copied before it runs; nothing of the client is read after it.
class DoomedClient
    : public qb::io::use<DoomedClient>::tcp::ssl::client<>
    , public qb::io::async::destructible_in_handlers<DoomedClient> {
public:
    using Protocol = qb::protocol::text::command<DoomedClient>;
    using Hook     = std::function<void()>;

    Seen *seen             = nullptr;
    Hook  on_pending_write = nullptr; ///< never named as a member of qb's io objects: io<> looks names up in this class
    Hook  on_eof           = nullptr;
    bool  pause_on_first   = false; ///< the first message suspends the reading: what follows it is retained

    void
    on(Protocol::message &&) {
        if (pause_on_first && seen->messages == 0u)
            this->pause_reading();
        ++seen->messages;
    }
    void
    on(qb::io::async::event::pending_write &&) {
        ++seen->pending_writes;
        const Hook hook = on_pending_write;
        if (hook)
            hook();
    }
    void
    on(qb::io::async::event::eof &&) {
        ++seen->eofs;
        const Hook hook = on_eof;
        if (hook)
            hook();
    }
    void
    on(qb::io::async::event::disconnected &&) {
        ++seen->disconnected;
    }

    /// What libev's fd_kill() does to the watcher of a descriptor its backend refused: stops it, and feeds it an error
    /// with a readability and a writability.
    void
    killed_as_fd_kill_does() noexcept {
        qb::io::test::plant_the_loops_kill(this->_async_event);
    }
};

/// A standalone TLS client whose protocol is `handshake<>`, derived from `destructible_in_handlers<itself>`: told
/// `on(event::handshake&&)` by its read pass once its handshake has completed.
class DoomedInItsHandshake
    : public qb::io::use<DoomedInItsHandshake>::tcp::ssl::client<>
    , public qb::io::async::destructible_in_handlers<DoomedInItsHandshake> {
public:
    using Protocol = qb::io::protocol::handshake<DoomedInItsHandshake>;
    using Hook     = std::function<void()>;

    Seen *seen         = nullptr;
    Hook  on_handshake = nullptr;
    bool  then_throws  = false;

    void
    on(qb::io::async::event::handshake &&) {
        ++seen->handshakes;
        const Hook hook   = on_handshake;
        const bool throws = then_throws;
        if (hook)
            hook();
        if (throws)
            throw std::runtime_error("a handler threw after its hook");
    }
    void
    on(qb::io::async::event::disconnected &&) {
        ++seen->disconnected;
    }
};
} // namespace tls_read_wants_write_test

// The read drives a renegotiation, output queued waits for its end (`tls_read_drives()`): the client destroyed in that
// pending_write, the dispatch reads no event of it.
TEST_F(TlsReadWantsWrite, AClientDestroyedInThePendingWriteOfARenegotiationTheReadDrives) {
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    Seen       seen;
    auto       client = std::make_unique<DoomedClient>();
    client->seen      = &seen;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client->transport()));
    client->start();
    pump(20ms);
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1);
    ASSERT_TRUE(pump_while_not([&] { return SSL_in_init(client->transport().ssl_handle()) == 1; }))
        << "the client never answered the HelloRequest";
    pump(20ms);
    bool rehandshaking       = false;
    client->on_pending_write = [&] {
        rehandshaking = client->transport().rehandshaking();
        client.reset();
    };
    *client << "data\n"; // queued while the renegotiation is under way: the read drives it
    EXPECT_TRUE(pump_while_not([&] { return client == nullptr; })) << "the pending_write never came";
    pump(20ms);
    EXPECT_TRUE(rehandshaking) << "the case proves nothing: no renegotiation was under way at the pending_write";
    EXPECT_EQ(seen.pending_writes, 1u);
    EXPECT_EQ(seen.disconnected, 0u);
}

// The same pending_write, of a dispatch its loop killed -- the watcher stopped, an error fed with a readability and a
// writability --: the loop's error is read from the dispatch's event once the handlers have returned, and that event is
// the destroyed client's. Its bits outlive the client -- the event's storage goes back to a pool --, so a dispatch that
// read them took the kill for the dead client's, and ended it.
TEST_F(TlsReadWantsWrite, AClientDestroyedInThePendingWriteOfARenegotiationADispatchItsLoopKilledDrives) {
    RawContext context{RawContext::role::server, TLS1_2_VERSION};
    RawPeer    peer{context, RawContext::role::server};
    Seen       seen;
    auto       client = std::make_unique<DoomedClient>();
    client->seen      = &seen;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client->transport()));
    client->start();
    pump(20ms);
    ASSERT_EQ(SSL_renegotiate(peer.ssl), 1);
    ERR_clear_error();
    ASSERT_EQ(SSL_do_handshake(peer.ssl), 1);
    ASSERT_TRUE(pump_while_not([&] { return SSL_in_init(client->transport().ssl_handle()) == 1; }))
        << "the client never answered the HelloRequest";
    pump(20ms);
    bool rehandshaking       = false;
    client->on_pending_write = [&] {
        rehandshaking = client->transport().rehandshaking();
        client.reset();
    };
    *client << "data\n";              // queued while the renegotiation is under way: the read drives it
    client->killed_as_fd_kill_does(); // and the dispatch that does is the loop's kill
    EXPECT_TRUE(pump_while_not([&] { return client == nullptr; })) << "the pending_write never came";
    pump(20ms);
    EXPECT_TRUE(rehandshaking) << "the case proves nothing: no renegotiation was under way at the pending_write";
    EXPECT_EQ(seen.pending_writes, 1u);
    EXPECT_EQ(seen.disconnected, 0u) << "a destroyed client was ended for the loop's error";
}

// A write its first handshake holds -- OpenSSL waits for the server's flight (`tls_took_nothing()`): the client
// destroyed in that pending_write, the dispatch reads no event of it.
TEST_F(TlsReadWantsWrite, AClientDestroyedInThePendingWriteOfAWriteItsFirstHandshakeHolds) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    Seen       seen;
    auto       client = std::make_unique<DoomedClient>();
    client->seen      = &seen;
    client->transport().set_insecure();
    const int ret = client->transport().n_connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
    const int err = qb::io::socket::get_last_errno();
    ASSERT_TRUE(ret == 0 || qb::io::socket_no_error(err)) << "n_connect: " << ret << ", error " << err;
    ASSERT_EQ(listener.accept(peer.tcp), qb::io::SocketStatus::Done);
    ASSERT_NO_FATAL_FAILURE(peer.attach()); // the raw server answers nothing: the client's handshake waits for it
    // The ClientHello leaves: the connection is up, and the client's handshake waits for the server's flight.
    wait_for([&] { return client->transport().handshake_status() != 0 || readable_now(peer.tcp.native_handle()); });
    ASSERT_EQ(client->transport().handshake_status(), 0);
    ASSERT_TRUE(readable_now(peer.tcp.native_handle())) << "the case proves nothing: the ClientHello never left";
    bool waits_for_the_peer  = false;
    client->on_pending_write = [&] {
        waits_for_the_peer = client->transport().write_wants_read();
        client.reset();
    };
    *client << "data\n";
    client->start(); // the write drives the handshake, and waits for the server's flight
    EXPECT_TRUE(pump_while_not([&] { return client == nullptr; })) << "the pending_write never came";
    pump(20ms);
    EXPECT_TRUE(waits_for_the_peer) << "the case proves nothing: the write did not wait for the server's flight";
    EXPECT_EQ(seen.pending_writes, 1u);
    EXPECT_EQ(seen.disconnected, 0u);
}

// The slice a resume asked for: its eof, then the input TLS holds -- read after the slice (`suspended_read()`): the
// client destroyed in that eof, nothing of it is read.
TEST_F(TlsReadWantsWrite, AClientDestroyedInTheEofOfTheSliceAResumeAsked) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    Seen       seen;
    auto       client      = std::make_unique<DoomedClient>();
    client->seen           = &seen;
    client->pause_on_first = true;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client->transport()));
    client->start();
    ASSERT_TRUE(peer.write("one\ntwo\n")); // one record: both in one read
    ASSERT_TRUE(pump_while_not([&] { return seen.messages == 1u; })) << "the first message never came";
    pump(20ms);
    ASSERT_EQ(seen.messages, 1u) << "the case proves nothing: the suspension did not retain the second message";
    client->on_eof = [&] {
        client.reset();
    };
    client->resume_reading(); // the retained message is sliced from the loop, by a dispatch of its own
    EXPECT_TRUE(pump_while_not([&] { return client == nullptr; })) << "the eof of the slice never came";
    pump(20ms);
    EXPECT_EQ(seen.messages, 2u);
    EXPECT_EQ(seen.disconnected, 0u);
}

// `on(event::handshake&&)`, the handler of a client whose protocol is `handshake<>`: its read pass calls it as a
// message's, once the handshake has completed and the peer's first record has come. The client destroyed there, the
// read pass reads nothing more of it.
TEST_F(TlsReadWantsWrite, AClientDestroyedInItsHandshakeHandler) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    Seen       seen;
    auto       client = std::make_unique<DoomedInItsHandshake>();
    client->seen      = &seen;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client->transport()));
    client->on_handshake = [&] {
        client.reset();
    };
    client->start();
    ASSERT_TRUE(peer.write("first\n")); // the read that brings it runs the protocol, which tells the handshake
    EXPECT_TRUE(pump_while_not([&] { return client == nullptr; })) << "on(event::handshake) never came";
    pump(20ms);
    EXPECT_EQ(seen.handshakes, 1u);
    EXPECT_EQ(seen.disconnected, 0u);
}

TEST_F(TlsReadWantsWrite, AClientDestroyedInItsHandshakeHandlerThatThenThrows) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    Seen       seen;
    auto       client = std::make_unique<DoomedInItsHandshake>();
    client->seen      = &seen;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client->transport()));
    client->on_handshake = [&] {
        client.reset();
    };
    client->then_throws = true;
    client->start();
    ASSERT_TRUE(peer.write("first\n"));
    EXPECT_TRUE(pump_while_not([&] { return client == nullptr; })) << "on(event::handshake) never came";
    pump(20ms);
    EXPECT_EQ(seen.handshakes, 1u);
    EXPECT_EQ(seen.disconnected, 0u) << "the client its handler destroyed was ended for the throw";
}

// The same client, not destroyed: told its handshake once, it goes on, and ends as any client.
TEST_F(TlsReadWantsWrite, AClientNotDestroyedInItsHandshakeHandlerGoesOn) {
    RawContext context{RawContext::role::server};
    RawPeer    peer{context, RawContext::role::server};
    Seen       seen;
    auto       client = std::make_unique<DoomedInItsHandshake>();
    client->seen      = &seen;
    ASSERT_NO_FATAL_FAILURE(connect_to(peer, client->transport()));
    client->start();
    ASSERT_TRUE(peer.write("first\n"));
    EXPECT_TRUE(pump_while_not([&] { return seen.handshakes == 1u; })) << "on(event::handshake) never came";
    pump(20ms);
    EXPECT_EQ(seen.handshakes, 1u);
    EXPECT_EQ(seen.disconnected, 0u);
    client->disconnect();
    EXPECT_TRUE(pump_while_not([&] { return seen.disconnected == 1u; })) << "its own disconnect() never ended it";
}

// ---- An object drives the handshake its transport is in to its end ------------------------------------------------
//
// Whatever half it is -- `input<>`, `output<>`, `io<>` -- and whatever side: with nothing to write, an object started on a
// TLS transport whose handshake is not over ends it. On the server's side an `output<>` answered nothing before its first
// publication. On the client's side nothing sent the ClientHello of an `input<>` or an `io<>`: each end waited for the
// other. Here every object of the six runs with TLS 1.2 and 1.3 against the raw peer.

namespace tls_read_wants_write_test {

constexpr int kDeadline = 77; ///< The reason an object gives when its deadline comes first.

/// What an object's handlers were told.
struct Told {
    std::size_t     disconnected = 0;
    std::size_t     eos          = 0;
    std::size_t     pings        = 0;
    int             reason       = -99;
    std::error_code error;
    std::string     message;

    void
    end(const qb::io::async::event::disconnected &event) {
        ++disconnected;
        reason  = event.reason;
        error   = event.error_code;
        message = event.message;
    }
};

/// An object on `input<>` alone, with a deadline.
template <typename Socket>
class DriveInput
    : public qb::io::async::input<DriveInput<Socket>>
    , public qb::io::istream<Socket>
    , public qb::io::async::with_timeout<DriveInput<Socket>> {
    using base = qb::io::async::input<DriveInput>;

public:
    static constexpr bool reads = true, writes = false;
    using Protocol = qb::protocol::text::command<DriveInput>;
    Told told;

    DriveInput()
        : qb::io::async::with_timeout<DriveInput>(qb::duration::zero()) {
        this->template switch_protocol<Protocol>(*this);
    }
    void
    on(typename Protocol::message &&message) {
        told.pings += message.text == "ping";
    }
    void
    on(qb::io::async::event::disconnected &&event) {
        told.end(event);
    }
    void
    on(qb::io::async::event::timer &) {
        base::disconnect(kDeadline);
    }
    [[nodiscard]] int
    watching() const noexcept {
        return base::_async_event.events;
    }
};

/// An object on `output<>` alone, with a deadline.
template <typename Socket>
class DriveOutput
    : public qb::io::async::output<DriveOutput<Socket>>
    , public qb::io::ostream<Socket>
    , public qb::io::async::with_timeout<DriveOutput<Socket>> {
    using base = qb::io::async::output<DriveOutput>;

public:
    static constexpr bool reads = false, writes = true;
    Told                  told;

    DriveOutput()
        : qb::io::async::with_timeout<DriveOutput>(qb::duration::zero()) {}
    /// No cap: what the publish() of output<> asks.
    [[nodiscard]] static constexpr std::size_t
    max_write_buffer_size() noexcept {
        return static_cast<std::size_t>(-1);
    }
    void
    on(qb::io::async::event::eos &&) {
        ++told.eos;
    }
    void
    on(qb::io::async::event::disconnected &&event) {
        told.end(event);
    }
    void
    on(qb::io::async::event::timer &) {
        base::disconnect(kDeadline);
    }
    /// Queues `text` and asks for the write pass that sends it.
    char *
    send_text(std::string_view text) {
        char *const queued = static_cast<qb::io::ostream<Socket> &>(*this).publish(text.data(), text.size());
        base::ready_to_write();
        return queued;
    }
    [[nodiscard]] int
    watching() const noexcept {
        return base::_async_event.events;
    }
};

/// An object on `io<>`, with a deadline.
template <typename Socket>
class DriveBoth
    : public qb::io::async::io<DriveBoth<Socket>>
    , public qb::io::stream<Socket>
    , public qb::io::async::with_timeout<DriveBoth<Socket>> {
    using base = qb::io::async::io<DriveBoth>;

public:
    static constexpr bool reads = true, writes = true;
    using Protocol = qb::protocol::text::command<DriveBoth>;
    Told told;

    DriveBoth()
        : qb::io::async::with_timeout<DriveBoth>(qb::duration::zero()) {
        this->template switch_protocol<Protocol>(*this);
    }
    void
    on(typename Protocol::message &&message) {
        told.pings += message.text == "ping";
    }
    void
    on(qb::io::async::event::eos &&) {
        ++told.eos;
    }
    void
    on(qb::io::async::event::disconnected &&event) {
        told.end(event);
    }
    void
    on(qb::io::async::event::timer &) {
        base::disconnect(kDeadline);
    }
    /// Queues `text` and asks for the write pass that sends it.
    char *
    send_text(std::string_view text) {
        char *const queued = static_cast<qb::io::stream<Socket> &>(*this).publish(text.data(), text.size());
        base::ready_to_write();
        return queued;
    }
    [[nodiscard]] int
    watching() const noexcept {
        return base::_async_event.events;
    }
};

/// A socket built on qb's. None of these names belongs to the handshake the object drives.
class OwnTlsSocket : public qb::io::tcp::ssl::socket {
public:
    mutable int asked = 0;
    [[nodiscard]] bool
    read_wants_write() const noexcept {
        ++asked;
        return false;
    }
    int handshake_status() = delete;
    [[nodiscard]] bool
    handshake_wants_write() const noexcept {
        ++asked;
        return true;
    }
};
static_assert(qb::io::async::detail::tls_io<DriveOutput<OwnTlsSocket>>);
static_assert(qb::io::async::detail::steps_handshake<DriveOutput<OwnTlsSocket>>);

/// The fixture can step either socket by hand. Only a socket built on qb's is stepped by the object.
using HeldTlsSocket = qb::io::test::wrapped_tls_socket;
static_assert(!qb::io::async::detail::tls_io<DriveBoth<HeldTlsSocket>> && !qb::io::async::detail::tls_io<DriveOutput<HeldTlsSocket>>);

class CountedHeldTlsSocket : public HeldTlsSocket {
public:
    int         steps      = 0;
    mutable int directions = 0;

    int
    handshake_status() noexcept {
        ++steps;
        return _tls.handshake_status();
    }
    [[nodiscard]] bool
    handshake_wants_write() const noexcept {
        ++directions;
        return _tls.handshake_wants_write();
    }
};
static_assert(!qb::io::async::detail::steps_handshake<DriveOutput<CountedHeldTlsSocket>>);

qb::io::tcp::ssl::socket &
session_of(qb::io::tcp::ssl::socket &socket) {
    return socket;
}
qb::io::tcp::ssl::socket &
session_of(HeldTlsSocket &socket) {
    return socket.tls();
}

struct Side {
    const char *name;
    bool        server; ///< The object is the server's end.
    int         version;
};
constexpr Side kSides[] = {
    {"the server, TLS 1.3", true, TLS1_3_VERSION},
    {"the server, TLS 1.2", true, TLS1_2_VERSION},
    {"the client, TLS 1.3", false, TLS1_3_VERSION},
    {"the client, TLS 1.2", false, TLS1_2_VERSION}
};

/// An object of the case's on one side of a connection whose handshake has not begun, the raw peer on the other.
template <typename Object>
struct Wired {
    RawContext context;
    RawPeer    peer;
    Object     object;

    Wired(const Side &side, qb::io::tcp::listener &listener)
        : context(side.server ? RawContext::role::client : RawContext::role::server, side.version)
        , peer(context, side.server ? RawContext::role::client : RawContext::role::server) {
        connect(side, listener);
    }

    void
    connect(const Side &side, qb::io::tcp::listener &listener) {
        auto &transport = session_of(object.transport());
        if (side.server) {
            qb::io::tcp::ssl::listener tls_listener;
            tls_listener.init(qb::io::ssl::create_server_context(TLS_server_method(), qb::io::test::ssl_resource_path("cert.pem"),
                                                                 qb::io::test::ssl_resource_path("key.pem")));
            ASSERT_EQ(tls_listener.listen_v4(0, "127.0.0.1"), 0);
            ASSERT_EQ(peer.tcp.connect_v4("127.0.0.1", tls_listener.local_endpoint().port()), qb::io::SocketStatus::Done);
            ASSERT_TRUE(qb::io::test::wait_acceptable_within(tls_listener.native_handle()));
            ASSERT_EQ(tls_listener.accept(transport), 0);
        } else {
            transport.set_insecure();
            static_cast<void>(transport.n_connect(qb::io::endpoint{"127.0.0.1", listener.local_endpoint().port()}, "localhost"));
            ASSERT_TRUE(qb::io::test::wait_acceptable_within(listener.native_handle()));
            ASSERT_EQ(listener.accept(peer.tcp), qb::io::SocketStatus::Done);
        }
        ASSERT_NO_FATAL_FAILURE(peer.attach());
    }

    /// The loop and the peer run until both ends say the handshake is over.
    [[nodiscard]] bool
    both_end() {
        int theirs = 0;
        return pump_while_not([&] {
                   if (theirs == 0)
                       theirs = peer.handshake_step();
                   return theirs != 0 && (object.told.disconnected != 0u || session_of(object.transport()).handshake_complete());
               })
               && theirs == 1 && object.told.disconnected == 0u;
    }

    /// The handshake is in its middle: the object's first message, or its answer to the peer's, has reached the peer.
    [[nodiscard]] bool
    reaches_the_middle(const Side &side) {
        if (side.server && peer.handshake_step() != 0)
            return false;
        return pump_while_not([&] { return readable_now(peer.tcp.native_handle()); });
    }
};

template <typename Object>
class TlsHandshakeDrive : public TlsReadWantsWrite {};
using DrivenObjects =
    ::testing::Types<DriveInput<qb::io::tcp::ssl::socket>, DriveOutput<qb::io::tcp::ssl::socket>, DriveBoth<qb::io::tcp::ssl::socket>>;
using WritingObjects = ::testing::Types<DriveOutput<qb::io::tcp::ssl::socket>, DriveBoth<qb::io::tcp::ssl::socket>>;
using ReadingObjects = ::testing::Types<DriveInput<qb::io::tcp::ssl::socket>, DriveBoth<qb::io::tcp::ssl::socket>>;
TYPED_TEST_SUITE(TlsHandshakeDrive, DrivenObjects);

template <typename Object>
class TlsHandshakeDriveOfAWriter : public TlsReadWantsWrite {};
TYPED_TEST_SUITE(TlsHandshakeDriveOfAWriter, WritingObjects);

template <typename Object>
class TlsHandshakeDriveOfAReader : public TlsReadWantsWrite {};
TYPED_TEST_SUITE(TlsHandshakeDriveOfAReader, ReadingObjects);

} // namespace tls_read_wants_write_test

TYPED_TEST(TlsHandshakeDrive, AnObjectStartedWithNothingToWriteEndsItsHandshakeThenSleeps) {
    for (const auto &side : kSides) {
        SCOPED_TRACE(side.name);
        Wired<TypeParam> wired{side, this->listener};
        if (this->HasFatalFailure())
            return;
        wired.object.start();
        EXPECT_TRUE(wired.both_end()) << "each end waits for the other: " << wired.object.told.message;
        pump(20ms); // the tickets of a TLS 1.3 server
        const Told told = wired.object.told;
        EXPECT_EQ(told.disconnected, 0u) << told.message;
        // start() asks output<> for one write pass, whose eos is told at once; the end of the handshake tells none.
        EXPECT_EQ(told.eos, TypeParam::reads ? 0u : 1u);
        EXPECT_EQ(spell(wired.object.watching()), TypeParam::reads ? "EV_READ" : "nothing");
        EXPECT_LE(events_in(kPasses), kIdleEvents) << "the loop is woken once the handshake is over";
        if constexpr (TypeParam::reads) {
            ASSERT_TRUE(wired.peer.write("ping\n"));
            EXPECT_TRUE(pump_while_not([&] { return wired.object.told.pings == 1u; })) << "the first message was never read";
        }
        if constexpr (TypeParam::writes) {
            ASSERT_NE(wired.object.send_text("hello\n"), nullptr);
            EXPECT_TRUE(wired.peer.pump_until([&] { return wired.peer.received == "hello\n"; })) << "the first output never arrived";
        }
    }
}

TYPED_TEST(TlsHandshakeDrive, AHandshakeThatWaitsForItsPeerDoesNotWakeTheLoop) {
    for (const auto &side : kSides) {
        SCOPED_TRACE(side.name);
        Wired<TypeParam> wired{side, this->listener};
        if (this->HasFatalFailure())
            return;
        wired.object.start();
        pump(20ms); // a server has nothing to answer yet; a client's first message has left
        EXPECT_EQ(readable_now(wired.peer.tcp.native_handle()), !side.server);
        EXPECT_EQ(spell(wired.object.watching()), "EV_READ");
        EXPECT_LE(events_in(kPasses), kIdleEvents) << "the loop is woken while the handshake waits for the peer";
        EXPECT_EQ(wired.object.told.disconnected, 0u);
        EXPECT_TRUE(wired.both_end());
    }
}

TYPED_TEST(TlsHandshakeDrive, APeerThatLeavesInTheMiddleEndsTheObjectOnce) {
    for (const auto &side : kSides) {
        SCOPED_TRACE(side.name);
        Wired<TypeParam> wired{side, this->listener};
        if (this->HasFatalFailure())
            return;
        wired.object.start();
        ASSERT_TRUE(wired.reaches_the_middle(side));
        ASSERT_FALSE(wired.object.transport().handshake_complete());
        wired.peer.tcp.close();
        EXPECT_TRUE(pump_while_not([&] { return wired.object.told.disconnected != 0u; })) << "the object never knew its peer left";
        pump(20ms);
        EXPECT_EQ(wired.object.told.disconnected, 1u);
        EXPECT_EQ(wired.object.told.reason, 0);
        EXPECT_TRUE(wired.object.told.error) << "a handshake cut short was told as a clean end";
    }
}

TYPED_TEST(TlsHandshakeDrive, AHandshakeThatFailsEndsTheObjectOnceWithItsReason) {
    for (const auto &side : kSides) {
        SCOPED_TRACE(side.name);
        Wired<TypeParam> wired{side, this->listener};
        if (this->HasFatalFailure())
            return;
        wired.object.start();
        constexpr std::string_view text = "HTTP/1.1 400 Bad Request\r\n\r\n";
        ASSERT_EQ(wired.peer.tcp.write(text.data(), text.size()), static_cast<int>(text.size()));
        EXPECT_TRUE(pump_while_not([&] { return wired.object.told.disconnected != 0u; })) << "a refused handshake never ended";
        pump(20ms);
        EXPECT_EQ(wired.object.told.disconnected, 1u);
        EXPECT_EQ(wired.object.told.reason, 0);
        EXPECT_TRUE(wired.object.told.error);
        EXPECT_NE(wired.object.told.error.category(), std::system_category()) << "not what OpenSSL said: " << wired.object.told.error.message();
        EXPECT_FALSE(wired.object.told.message.empty());
    }
}

TYPED_TEST(TlsHandshakeDrive, ADeadlineThatComesDuringTheHandshakeEndsTheObjectWithItsReason) {
    for (const auto &side : kSides) {
        SCOPED_TRACE(side.name);
        Wired<TypeParam> wired{side, this->listener};
        if (this->HasFatalFailure())
            return;
        wired.object.start();
        ASSERT_TRUE(wired.reaches_the_middle(side));
        wired.object.setTimeout(30ms);
        EXPECT_TRUE(pump_while_not([&] { return wired.object.told.disconnected != 0u; })) << "the deadline ended nothing";
        pump(20ms);
        EXPECT_EQ(wired.object.told.disconnected, 1u);
        EXPECT_EQ(wired.object.told.reason, kDeadline);
    }
}

// What was published before start() on the client's side: its write begins the handshake, and it arrives.
TYPED_TEST(TlsHandshakeDriveOfAWriter, OutputPublishedBeforeTheStartArrivesOnceTheHandshakeIsOver) {
    for (const auto &side : kSides) {
        SCOPED_TRACE(side.name);
        Wired<TypeParam> wired{side, this->listener};
        if (this->HasFatalFailure())
            return;
        ASSERT_NE(wired.object.send_text("hello\n"), nullptr);
        wired.object.start();
        EXPECT_TRUE(wired.both_end()) << wired.object.told.message;
        EXPECT_TRUE(wired.peer.pump_until([&] { return wired.peer.received == "hello\n"; })) << "the output never arrived";
        EXPECT_EQ(wired.object.told.disconnected, 0u);
        EXPECT_EQ(wired.object.told.eos, 1u);
    }
}

// A reading suspended before the start, or suspended and resumed before the loop ran: the handshake goes on, no message
// is handed over under the suspension.
TYPED_TEST(TlsHandshakeDriveOfAReader, ASuspendedReadingDoesNotHoldTheHandshake) {
    for (const auto &side : kSides) {
        for (const bool resumed : {false, true}) {
            SCOPED_TRACE(std::string(side.name) + (resumed ? ", resumed at once" : ", suspended"));
            Wired<TypeParam> wired{side, this->listener};
            if (this->HasFatalFailure())
                return;
            wired.object.pause_reading();
            wired.object.start();
            if (resumed)
                wired.object.resume_reading();
            EXPECT_TRUE(wired.both_end()) << "the suspended object left its peer waiting";
            ASSERT_TRUE(wired.peer.write("ping\n"));
            if (!resumed) {
                pump(50ms);
                EXPECT_EQ(wired.object.told.pings, 0u) << "a suspended object was handed a message";
                wired.object.resume_reading();
            }
            EXPECT_TRUE(pump_while_not([&] { return wired.object.told.pings == 1u; }));
            EXPECT_EQ(wired.object.told.disconnected, 0u);
            EXPECT_EQ(wired.object.told.eos, 0u) << "an eos nobody asked for: the writability was the handshake's";
        }
    }
}

// The first send after a connect that failed answers EPIPE on macOS, the connect's own error left in SO_ERROR: the step
// tells that one. A connection that was up tells the error of its own call, whatever SO_ERROR holds, and one that holds
// none keeps its EPIPE. The BIO answers the EPIPE here, on every system.
TEST_F(TlsReadWantsWrite, AStepThatFailsWithABrokenPipeTellsTheErrorOfTheConnectThatFailed) {
    using qb::io::socket;
    const auto held_error = [](qb::io::tcp::socket &of) { // the error the system holds for it, waited for and taken
        int error = 0;
        static_cast<void>(pump_while_not([&] { return error != 0 || (of.get_optval(SOL_SOCKET, SO_ERROR, error) == 0 && error != 0); }, 10s));
        return error;
    };
    { // refused: nobody listens there
        qb::io::inet::socket nobody;
        ASSERT_TRUE(nobody.open());
        ASSERT_EQ(nobody.bind("127.0.0.1", 0), 0);
        const qb::io::endpoint endpoint{"127.0.0.1", nobody.local_endpoint().port()};
#if defined(__APPLE__)
        nobody.close(); // held, macOS drops the SYN and the connect lasts 7.8 s; let go, it is refused at once
#endif
        qb::io::tcp::ssl::socket client;
        client.set_insecure();
        static_cast<void>(client.n_connect(endpoint, "localhost"));
        qb::io::tcp::socket plain; // the same connect, begun after it: once it has failed, so has the client's
        static_cast<void>(plain.n_connect(endpoint));
        const int own = held_error(plain);
        ASSERT_NE(own, 0) << "the case proves nothing: the connect did not fail";
#if defined(_WIN32)
        static_cast<void>(held_error(client)); // two refusals two seconds later end in either order there; asked, its error stays
#endif
        ASSERT_TRUE(qb::io::ssl::attach_socket(client.ssl_handle(), client.native_handle()));
        ASSERT_NO_FATAL_FAILURE(refuse::install(client.ssl_handle()));
        refuse::fail_with = EPIPE;
        EXPECT_EQ(client.handshake_status(), -1);
        EXPECT_EQ(socket::get_last_errno(), own);
    }
    { // up, and nothing held: the EPIPE is the call's own
        Wired<DriveBoth<qb::io::tcp::ssl::socket>> wired{kSides[2], listener};
        auto                                      &client = wired.object.transport();
        ASSERT_TRUE(qb::io::ssl::attach_socket(client.ssl_handle(), client.native_handle()));
        ASSERT_NO_FATAL_FAILURE(refuse::install(client.ssl_handle()));
        refuse::fail_with = EPIPE;
        EXPECT_EQ(client.handshake_status(), -1);
        EXPECT_EQ(socket::get_last_errno(), EPIPE);
    }
#if defined(__linux__) // where the reset waits in SO_ERROR for the call that reads it
    {                  // up, its ClientHello sent, then reset by its peer: the error the system holds is not the connect's
        Wired<DriveBoth<qb::io::tcp::ssl::socket>> wired{kSides[2], listener};
        auto                                      &client = wired.object.transport();
        ASSERT_EQ(client.handshake_status(), 0);
        ASSERT_NO_FATAL_FAILURE(refuse::install_reads(client.ssl_handle()));
        const ::linger reset{1, 0};
        ASSERT_EQ(wired.peer.tcp.set_optval(SOL_SOCKET, SO_LINGER, reset), 0);
        ::close(wired.peer.tcp.release_handle()); // the reset alone: a FIN before it would make the error held an EPIPE
        wait_for([&] { return readable_now(client.native_handle()); });
        refuse::read_fail_with = EPIPE;
        EXPECT_EQ(client.handshake_status(), -1);
        EXPECT_EQ(socket::get_last_errno(), EPIPE);
    }
#endif
}

// A step the program made before the start, whose message the socket had no room for: it is made again when the socket
// can take it, not when the peer, which waits for it, speaks.
TYPED_TEST(TlsHandshakeDrive, AStepTheSocketRefusedBeforeTheStartIsMadeAgain) {
    for (const auto &side : kSides) {
        for (const bool error : {false, true}) {
            SCOPED_TRACE(std::string(side.name) + (error ? ", ENOBUFS" : ", no room"));
            Wired<TypeParam> wired{side, this->listener};
            if (this->HasFatalFailure())
                return;
            auto &transport = wired.object.transport();
            if (side.server) {
                ASSERT_EQ(wired.peer.handshake_step(), 0); // the ClientHello leaves
                wait_for([&] { return readable_now(transport.native_handle()); });
            } else
                ASSERT_TRUE(qb::io::ssl::attach_socket(transport.ssl_handle(), transport.native_handle()));
            ASSERT_NO_FATAL_FAILURE(refuse::install(transport.ssl_handle()));
            refuse::would_block = error ? 0 : 1;
            refuse::fail_with   = error ? ENOBUFS : 0;
            ASSERT_EQ(transport.handshake_status(), 0);
            ASSERT_EQ(refuse::would_block + refuse::fail_with, 0) << "the case proves nothing: the step wrote nothing";
            EXPECT_TRUE(transport.read_wants_write());
            wired.object.start();
            EXPECT_TRUE(wired.both_end()) << "each end waits for the other: " << wired.object.told.message;
            EXPECT_FALSE(transport.read_wants_write());
        }
    }
}

// The same step made by the program on the SSL itself (`ssl_handle()`), of which qb is told nothing: the first one, or the
// one that answers the peer after a step of qb's own. Its message is still OpenSSL's to send and the peer waits for it: the
// object started on that session sends it, its reading suspended or not.
TYPED_TEST(TlsHandshakeDrive, AStepMadeOnTheSslItselfThatTheSocketRefusedIsMadeAgain) {
    for (const auto &side : kSides) {
        for (const bool after_a_step_of_qb : {false, true}) {
            for (const bool suspended : {false, true}) {
                if (suspended && !TypeParam::reads)
                    continue;
                SCOPED_TRACE(std::string(side.name) + (after_a_step_of_qb ? ", after a step of qb's" : ", the first step")
                             + (suspended ? ", suspended" : ""));
                Wired<TypeParam> wired{side, this->listener};
                if (this->HasFatalFailure())
                    return;
                auto      &transport = wired.object.transport();
                SSL *const ssl       = transport.ssl_handle();
                const auto handle    = transport.native_handle();
                if (after_a_step_of_qb) { // a client's ClientHello leaves; a server has nothing to read yet
                    const auto peer_socket = wired.peer.tcp.native_handle();
                    wait_for([&] { return transport.handshake_status() != 0 || side.server || readable_now(peer_socket); });
                    ASSERT_FALSE(transport.handshake_complete());
                }
                if (side.server || after_a_step_of_qb) {
                    ASSERT_EQ(wired.peer.handshake_step(), 0); // what this side answers: the ClientHello, or the server's flight
                    wait_for([&] { return readable_now(handle); });
                }
                ASSERT_TRUE(qb::io::ssl::attach_socket(ssl, handle));
                ASSERT_NO_FATAL_FAILURE(refuse::install(ssl));
                refuse::would_block = 1;
                ERR_clear_error();
                const int step = SSL_do_handshake(ssl);
                ASSERT_EQ(SSL_get_error(ssl, step), SSL_ERROR_WANT_WRITE) << "the case proves nothing: the step met no full socket";
                EXPECT_TRUE(transport.read_wants_write());
                if constexpr (TypeParam::reads) {
                    if (suspended)
                        wired.object.pause_reading();
                }
                wired.object.start();
                ASSERT_TRUE(wired.both_end()) << "each end waits for the other, the object watching " << spell(wired.object.watching());
                EXPECT_FALSE(transport.read_wants_write());
                const std::size_t owed = TypeParam::reads ? 0u : 1u; // an output<>'s start()
                wait_for([&] { return wired.object.told.eos >= owed; });
                pump(20ms);
                EXPECT_EQ(wired.object.told.eos, owed);
            }
        }
    }
}

// A later handshake begun so, a renegotiation, whose ClientHello the socket refused: the start of a stopped object sends
// it, and so does the resume of a suspended one, which watched nothing. An output<>, which reads nothing, drives a later
// handshake with its next output.
TYPED_TEST(TlsHandshakeDrive, ARenegotiationBegunOnTheSslItselfGoesOnAtTheStartOrTheResume) {
    for (const bool resumed : {false, true}) {
        if (resumed && !TypeParam::reads)
            continue;
        SCOPED_TRACE(resumed ? "resumed" : "started again");
        Wired<TypeParam> wired{kSides[3], this->listener}; // the client, TLS 1.2
        if (this->HasFatalFailure())
            return;
        SSL_set_options(wired.peer.ssl, SSL_OP_ALLOW_CLIENT_RENEGOTIATION);
        wired.object.start();
        ASSERT_TRUE(wired.both_end());
        pump(20ms);
        if constexpr (TypeParam::reads) {
            if (resumed)
                wired.object.pause_reading();
        }
        if (!resumed)
            wired.object.stop();
        auto      &transport = wired.object.transport();
        SSL *const ssl       = transport.ssl_handle();
        ASSERT_NO_FATAL_FAILURE(refuse::install(ssl));
        refuse::would_block = 1;
        ASSERT_EQ(SSL_renegotiate(ssl), 1);
        ERR_clear_error();
        const int step = SSL_do_handshake(ssl);
        ASSERT_EQ(SSL_get_error(ssl, step), SSL_ERROR_WANT_WRITE) << "the case proves nothing: the step met no full socket";
        EXPECT_TRUE(transport.read_wants_write());
        if constexpr (TypeParam::reads) {
            if (resumed)
                wired.object.resume_reading();
        }
        if (!resumed)
            wired.object.start();
        if constexpr (!TypeParam::reads) {
            wait_for([&] { return wired.object.told.eos == 2u; }); // the start()'s own
            ASSERT_NE(wired.object.send_text("hello\n"), nullptr);
        }
        EXPECT_TRUE(wired.peer.pump_until([&] { return SSL_in_init(ssl) == 0 || wired.object.told.disconnected != 0u; }))
            << "the ClientHello never left, the object watching " << spell(wired.object.watching());
        EXPECT_FALSE(transport.read_wants_write());
        if constexpr (TypeParam::reads) {
            ASSERT_TRUE(wired.peer.write("ping\n"));
            EXPECT_TRUE(wired.peer.pump_until([&] { return wired.object.told.pings == 1u; }));
        } else
            EXPECT_TRUE(wired.peer.pump_until([&] { return wired.peer.received == "hello\n"; }));
        const std::size_t owed = TypeParam::reads ? 0u : 3u; // an output<>: one for each start(), one for its output
        wait_for([&] { return wired.object.told.eos >= owed; });
        pump(20ms);
        EXPECT_EQ(wired.object.told.disconnected, 0u) << wired.object.told.message;
        EXPECT_EQ(wired.object.told.eos, owed);
    }
}

// A record of the application's the socket had no room for waits to be written as well, and no handshake is under way: a
// reading resumed meanwhile reads at once, whenever that output leaves.
TEST_F(TlsReadWantsWrite, AReadingResumedWhileARecordWaitsForRoomReadsAtOnce) {
    for (const auto &side : kSides) {
        SCOPED_TRACE(side.name);
        Wired<DriveBoth<qb::io::tcp::ssl::socket>> wired{side, listener};
        if (HasFatalFailure())
            return;
        auto &object = wired.object;
        object.start();
        ASSERT_TRUE(wired.both_end());
        pump(20ms);
        object.pause_reading();
        SSL *const ssl = object.transport().ssl_handle();
        ASSERT_NO_FATAL_FAILURE(refuse::install(ssl));
        refuse::hold = true;
        ASSERT_NE(object.send_text("hello\n"), nullptr);
        wait_for([&] { return SSL_want_write(ssl); });
        ASSERT_TRUE(SSL_want_write(ssl)) << "the case proves nothing: OpenSSL holds no record";
        EXPECT_FALSE(object.transport().read_wants_write());
        ASSERT_TRUE(wired.peer.write("ping\n"));
        object.resume_reading();
        EXPECT_TRUE(pump_while_not([&] { return object.told.pings == 1u; })) << "the reading waits for the output to leave";
        refuse::hold = false;
        EXPECT_TRUE(wired.peer.pump_until([&] { return wired.peer.received == "hello\n"; })) << "the output never arrived";
        wait_for([&] { return object.told.eos != 0u; });
        EXPECT_EQ(object.told.disconnected, 0u);
        EXPECT_EQ(object.told.eos, 1u);
    }
}

// A client built on qb's TLS socket sends its ClientHello at start(), whatever its own names say.
TEST_F(TlsReadWantsWrite, AClientBuiltOnQbsStartsItsOwnHandshakeThroughQbs) {
    const auto drive = [&]<typename Object>() {
        for (const Side &side : kSides) {
            if (side.server)
                continue;
            SCOPED_TRACE(side.name);
            Wired<Object> wired{side, listener};
            if (HasFatalFailure())
                return;
            wired.object.start();
            ASSERT_TRUE(wired.reaches_the_middle(side)) << "the ClientHello never left";
            EXPECT_TRUE(wired.both_end()) << wired.object.told.message;
            EXPECT_EQ(wired.object.transport().asked, 0);
        }
    };
    drive.template operator()<DriveInput<OwnTlsSocket>>();
    drive.template operator()<DriveOutput<OwnTlsSocket>>();
    drive.template operator()<DriveBoth<OwnTlsSocket>>();
}

// Even with both members present, an empty output pass leaves the wrapper's handshake to the program.
TEST_F(TlsReadWantsWrite, AnOutputOnAWrapperWaitsForTheProgramsOwnHandshakeStep) {
    Wired<DriveOutput<CountedHeldTlsSocket>> wired{kSides[2], listener};
    auto                                    &socket = wired.object.transport();
    wired.object.start();
    ASSERT_TRUE(pump_while_not([&] { return wired.object.told.eos != 0u; }));
    EXPECT_EQ(wired.object.told.eos, 1u);
    EXPECT_EQ(spell(wired.object.watching()), "nothing");
    EXPECT_FALSE(readable_now(wired.peer.tcp.native_handle())) << "the ClientHello left by itself";
    EXPECT_EQ(socket.steps, 0);
    EXPECT_EQ(socket.directions, 0);
    ASSERT_EQ(socket.handshake_status(), 0);
    EXPECT_FALSE(socket.handshake_wants_write());
    EXPECT_EQ(socket.steps, 1);
    EXPECT_EQ(socket.directions, 1);
    EXPECT_TRUE(pump_while_not([&] { return readable_now(wired.peer.tcp.native_handle()); }));
    EXPECT_EQ(wired.object.told.disconnected, 0u);
}

// A socket that holds qb's as a member: the client waits for a step by hand and the server for its first publication.
TEST_F(TlsReadWantsWrite, AnObjectOverATransportThatSaysNoHandshakeStepWaitsAsBefore) {
    const Side &client = kSides[2];
    {
        Wired<DriveBoth<HeldTlsSocket>> wired{client, listener};
        wired.object.start();
        pump(50ms);
        EXPECT_FALSE(readable_now(wired.peer.tcp.native_handle())) << "the ClientHello left by itself";
        auto &transport = wired.object.transport().tls();
        ASSERT_EQ(transport.handshake_status(), 0); // the program's own first step, as before
        EXPECT_TRUE(wired.both_end());
        EXPECT_EQ(wired.object.told.disconnected, 0u);
    }
    {
        Wired<DriveOutput<HeldTlsSocket>> wired{kSides[0], listener};
        wired.object.start();
        ASSERT_EQ(wired.peer.handshake_step(), 0);
        pump(50ms);
        EXPECT_FALSE(readable_now(wired.peer.tcp.native_handle()));
        EXPECT_EQ(wired.object.told.eos, 1u);
        ASSERT_NE(wired.object.send_text("hello\n"), nullptr); // the first publication steps it, as before
        EXPECT_TRUE(wired.both_end());
        EXPECT_TRUE(wired.peer.pump_until([&] { return wired.peer.received == "hello\n"; }));
    }
}

// The socket has no room for the flight output<> answers with: the eos of start() is told when that flight has left, once.
TEST_F(TlsReadWantsWrite, AnOutputObjectWhoseFlightFindsNoRoomIsToldEosOnceItHasLeft) {
    Wired<DriveOutput<qb::io::tcp::ssl::socket>> wired{kSides[0], listener};
    ASSERT_EQ(wired.peer.handshake_step(), 0); // the ClientHello leaves
    const auto handle = wired.object.transport().native_handle();
    wait_for([&] { return readable_now(handle); });
    ASSERT_TRUE(readable_now(handle));
    ASSERT_NO_FATAL_FAILURE(refuse::install(wired.object.transport().ssl_handle()));
    refuse::would_block = 1;
    wired.object.start();
    qb::io::async::run(EVRUN_NOWAIT);
    ASSERT_EQ(refuse::would_block, 0) << "the case proves nothing: the pass drove no flight";
    EXPECT_EQ(wired.object.told.eos, 0u) << "told before its flight had left";
    EXPECT_EQ(spell(wired.object.watching()), "EV_WRITE");
    EXPECT_TRUE(wired.both_end());
    pump(20ms);
    EXPECT_EQ(wired.object.told.eos, 1u);
    EXPECT_EQ(wired.object.told.disconnected, 0u);
    EXPECT_EQ(spell(wired.object.watching()), "nothing");
}

// The step its peer's message asks of an output<> with nothing to write tells no eos: the start() had it. Nor does it when
// the socket has no room for it, once or twice, and it is made again on a writability. What is asked for during that wait
// earns its own eos, once: output, a write pass with nothing queued -- `ready_to_write()`, an empty `publish()` --, another
// start().
TEST_F(TlsReadWantsWrite, AStepAnOutputObjectMakesAgainForItsPeerIsToldNoEos) {
    using object_type = DriveOutput<qb::io::tcp::ssl::socket>;
    enum class meanwhile { nothing, output, empty_arm, empty_publish, restart };
    for (const auto &side : kSides) {
        for (const auto what : {meanwhile::nothing, meanwhile::output, meanwhile::empty_arm, meanwhile::empty_publish, meanwhile::restart}) {
            constexpr const char *kWhat[] = {", nothing asked", ", output", ", ready_to_write()", ", an empty publish()", ", another start()"};
            SCOPED_TRACE(std::string(side.name) + kWhat[static_cast<int>(what)]);
            Wired<object_type> wired{side, listener};
            if (HasFatalFailure())
                return;
            auto &object = wired.object;
            auto &out    = static_cast<qb::io::async::output<object_type> &>(object); // its publish(), not the transport's
            object.start();
            wait_for([&] { return object.told.eos != 0u; }); // a client's ClientHello leaves, a server has nothing to answer yet
            ASSERT_EQ(object.told.eos, 1u);
            ASSERT_TRUE(qb::io::ssl::attach_socket(object.transport().ssl_handle(), object.transport().native_handle()));
            ASSERT_NO_FATAL_FAILURE(refuse::install(object.transport().ssl_handle()));
            refuse::would_block = 2;
            const auto refused  = [&](int left) {
                return pump_while_not([&] {
                    if (refuse::would_block == 2)
                        static_cast<void>(wired.peer.handshake_step());
                    return refuse::would_block == left;
                });
            };
            ASSERT_TRUE(refused(1)) << "the case proves nothing: the step its peer asked for wrote nothing";
            ASSERT_EQ(spell(object.watching()), "EV_WRITE");
            EXPECT_EQ(object.told.eos, 1u);
            if (what == meanwhile::output)
                out.publish(std::string_view("hello\n"));
            else if (what == meanwhile::empty_arm)
                out.ready_to_write();
            else if (what == meanwhile::empty_publish)
                out.publish();
            else if (what == meanwhile::restart) {
                object.stop();
                object.start();
            }
            ASSERT_TRUE(refused(0));
            EXPECT_EQ(object.told.eos, 1u) << "told before the flight had left";
            EXPECT_TRUE(wired.both_end()) << object.told.message;
            if (what == meanwhile::output) {
                EXPECT_TRUE(wired.peer.pump_until([&] { return wired.peer.received == "hello\n"; })) << "the output never arrived";
            }
            const std::size_t owed = what == meanwhile::nothing ? 1u : 2u;
            wait_for([&] { return object.told.eos >= owed; });
            pump(20ms);
            EXPECT_EQ(object.told.eos, owed);
            EXPECT_EQ(spell(object.watching()), "nothing");
            out.ready_to_write(); // asked for once it is over: answered as on any transport
            wait_for([&] { return object.told.eos > owed; });
            pump(20ms);
            EXPECT_EQ(object.told.eos, owed + 1);
            EXPECT_EQ(object.told.disconnected, 0u);
        }
    }
}
