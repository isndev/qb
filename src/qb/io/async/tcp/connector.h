/**
 * @file qb/io/async/tcp/connector.h
 * @brief Asynchronous TCP connection establishment utilities
 *
 * This file provides utilities for establishing asynchronous TCP connections.
 * It defines the connector class template which handles the async connection
 * process and a connect function for initiating asynchronous connections.
 *
 * C++20 Coroutine Support:
 * ========================
 *
 * This file also provides C++20 coroutine awaiters for async TCP connections,
 * enabling `co_await` style programming:
 *
 * @code
 * #include <qb/io/async/tcp/connector.h>
 *
 * qb::io::async::task<void> my_connection() {
 *     using namespace std::chrono_literals;
 *
 *     auto socket = co_await qb::io::async::tcp::connect(
 *         qb::io::uri{"tcp://localhost:6379"},
 *         5s
 *     );
 *
 *     if (!socket) {
 *         // Connection failed
 *         co_return;
 *     }
 *
 *     // Use connected socket
 *     // ...
 * }
 * @endcode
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
 * @ingroup TCP
 */

#ifndef QB_IO_ASYNC_TCP_CONNECTOR_H
#define QB_IO_ASYNC_TCP_CONNECTOR_H

#include <atomic>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <system_error>
#include <type_traits>
#include <vector>

// <coroutine> belongs here, not beside the coroutine section further down: an #include
// processed inside `namespace qb::io::async::tcp` would declare
// `qb::io::async::tcp::std` rather than `::std`. It is harmless today only because
// something earlier already pulled these in -- an ordering accident, not a guarantee.
// See qbm/pgsql/src/qbm/pgsql/commands.h for the same defect caught live.
// qb/scripts/check-namespace-scoped-includes.py enforces this.
#ifdef __cpp_impl_coroutine
#include <coroutine>
#endif

#include <qb/io.h>
#include <qb/io/system/sys__socket.h>
#include <qb/utility/owned_callable.h>
#include "../../uri.h"
#include "../../transport/tcp.h"
#include "../event/io.h"
#include "../io.h"
#include "../listener.h"
#include "../teardown.h" /* detail::log_handler_exception (Huly QB-1283) */

namespace qb::io::async::detail {
/** The phase of a connector's connect -- the TCP connect, a STARTTLS negotiation, the TLS handshake --, declared out of
 *  the class template: a member enumeration of a specialization keyed by a closure has no name a compiled probe can
 *  spell, and the layout oracle could not compare it (Huly QB-1284). */
enum class connector_phase { connecting, negotiating, handshaking };

/// Whether a type is a `std::chrono::duration`: what a callback form of `connect()` refuses as its completion. Here, in
/// a namespace qb's headers declared in 3.3.0, never in one of its own under `qb::io::async::tcp`: a program that
/// imports that namespace and has a `detail` of its own would find the name ambiguous.
template <typename T>
inline constexpr bool is_a_duration = false;
template <typename Rep, typename Period>
inline constexpr bool is_a_duration<std::chrono::duration<Rep, Period>> = true;
} // namespace qb::io::async::detail

namespace qb::io::async::tcp {

/**
 * @brief Outcome of one step of a STARTTLS / opportunistic-TLS negotiation.
 *
 * A negotiator drives a plaintext exchange on the freshly-connected socket and,
 * on each readiness event, returns what it needs next. The connector reuses its
 * existing event-loop machinery (watcher, deadline, lifetime) to honor it:
 *   - want_write   : arm EV_WRITE and call the negotiator again when writable.
 *   - want_read    : arm EV_READ and call the negotiator again when readable.
 *   - upgrade      : negotiation agreed on TLS — set up client SSL on the (already
 *                    connected) fd and drive the TLS handshake to completion.
 *   - keep_plaintext: the peer declined TLS; deliver the socket as-is (the caller
 *                    is responsible for continuing in cleartext).
 *   - fail         : abort the connection.
 */
enum class starttls_action { want_write, want_read, upgrade, keep_plaintext, fail };

/**
 * @brief Default "no negotiation" policy — the connector performs a plain or
 *        direct-TLS connect exactly as before. `enabled == false` makes every
 *        STARTTLS branch `if constexpr`-discarded, so the classic path is unchanged.
 */
struct no_negotiation {
    static constexpr bool enabled = false;
};

/**
 * @brief Concept for a STARTTLS negotiator usable with the connector.
 *
 * A negotiator is a small, default-constructible state machine. After the TCP
 * connect completes, the connector calls `advance(plaintext_socket, revents)` on
 * each I/O readiness event; the negotiator performs its own non-blocking plaintext
 * I/O (it owns the wire format — PostgreSQL SSLRequest, SMTP/IMAP STARTTLS lines,
 * …) and returns a @ref starttls_action. `enabled` must be `true`.
 *
 * The connector clears the thread's last error before each `advance()`; a negotiator that answers `fail` because a
 * call of its own failed leaves that call's error there, and the connect is told it; one that refuses by decision (the
 * peer declined) leaves none, and the connect is told ECONNABORTED (since 3.4). One that throws answers `fail` by it:
 * the exception is logged, and the connect ends at once, told once (since 3.4, Huly QB-1353).
 */
template <typename N>
concept StarttlsNegotiator = requires(N n, qb::io::tcp::socket &s, int revents) {
    { N::enabled } -> std::convertible_to<bool>;
    { n.advance(s, revents) } -> std::same_as<starttls_action>;
};

/**
 * @class connector
 * @brief Handles asynchronous TCP connection establishment
 *
 * Manages non-blocking `n_connect`, completion on `EV_WRITE`, and an optional
 * monotonic deadline (`qb::mono_now()`) on a timer of its own, stopped when the
 * connect ends (one already past fails from the loop). The instance is kept alive with
 * `std::shared_ptr` and `self_hold_` until exactly one completion is delivered to
 * the user callback (so the object is not destroyed while libev still references
 * it) -- by its io watcher's hold while one is armed, by the deferred callback's
 * capture once a failure is deferred; a loop teardown (`listener::clear()`) that
 * drops either reclaims the connector and the user callback with it.
 *
 * **Fallback through the addresses (3.3, Huly QB-164).** A host name is resolved to every address of
 * the URI's family, and the addresses are tried in the resolver's order: one whose TCP connect is
 * refused, does not route, fails later (`SO_ERROR`) or does not answer within its share of the deadline
 * (`tcp::connect_attempt_budget`) is closed and the next is tried; the deadline stays the whole
 * connect's. A failure past the TCP connect -- the TLS handshake, a STARTTLS negotiation -- is final: the
 * next address would present the same server. So is a TLS setup the socket refuses before any handshake (a client
 * context that is not ok, a setting OpenSSL refuses): the next address would present the same context. Only a
 * descriptor the connector opens itself is replaced: a socket handed over already open keeps its one attempt.
 *
 * **What is no connection (3.4, Huly QB-1284).** An address refused with a would-block -- on Linux a Unix socket whose
 * server's backlog is full -- has nothing under way (`qb::io::socket::connect_in_progress()`), and a TCP connect that
 * reached the socket itself is undone (`qb::io::socket::refuse_self_connection()`: ECONNREFUSED): each is a failed TCP
 * connect as any other, the next address is tried, and no TLS or STARTTLS step is made. 3.3.0 took both for connected.
 *
 * **What each form is handed (3.4, Huly QB-1284).** A callback taking `(Socket_ &&)`: the socket -- never open on a
 * failure, carrying `tls_failure()` for a TLS one -- and the connect's own error in the thread's last error. A callback
 * taking `(Socket_ &&, std::error_code const &)`: the same socket and that error, typed, read from no slot. A
 * `co_await`: an optional, empty on a failure, and on a named awaiter `error()` -- the typed callback's code -- and
 * `message()`. The two paragraphs below say what each carries.
 *
 * **What a failed connect tells (3.4, Huly QB-1284).** The completion is handed a socket that
 * is NEVER open -- the empty one it always was -- and that carries, for a TLS handshake that failed, what the
 * handshake recorded: `tls_failure()` and `tls_failure_message()`. The thread's last error in the callback is the
 * connect's own, kept where the failure is met and set just before the call: the handshake's (the TLS marker,
 * `qb::io::ssl::failure_marker`, for a failure recorded; ECONNRESET for a reset), the refusal -- EAFNOSUPPORT for a
 * socket handed over open in another family than the address's --, ETIMEDOUT for the
 * deadline and an address's share, for no address the resolver's system code, else EADDRNOTAVAIL; the marker for a TLS setup refused
 * before any handshake, its record `ssl::error::setup_failed` or OpenSSL's reason; for a STARTTLS negotiation that
 * answered `fail` or threw, its own call's error, else ECONNABORTED; over several addresses, that of the attempt that ended the
 * run -- the last's, when each failed. Never the error of the connector's own teardown, nor one an earlier call of the
 * thread left: it is read only right after a call that documents its error, and cleared before
 * each connect step -- a step that sets none, which no call of qb's makes, is told ECONNABORTED. Never 0 (Huly QB-1284).
 *
 * **A completion may take the error, typed (3.4).** A `func` invocable with `(Socket_ &&,
 * std::error_code const &)` is called so -- by every callback form, and preferred where a callable accepts both shapes
 * (a generic lambda) --: the code is empty for a connected socket, else EXACTLY what a coroutine awaiter's `error()`
 * answers for the same failure (one function composes both): what TLS recorded, the resolver's answer for a name that
 * resolved to no address (`qb::io::resolver_category()`, or a system code), the system's error of the attempt that ended
 * the run. It reads no slot another call can write. The one-argument form and the thread's error stay as they were; a
 * callable of neither shape is refused at compile time.
 *
 * **A connect the system refuses memory (3.4, Huly QB-1392).** An allocation refused while the connect starts is thrown
 * out of `run()` -- of `connect()`, of the `co_await` --, and no completion is called. Once `run()` has returned nobody is
 * there to throw to, and the completion is told, once: a failure that cannot be put to the loop's next turn is told on
 * this one, with its own error, and a next address that cannot be tried for want of memory -- the watcher of its
 * descriptor, a timer -- ends the connect, `qb::io::socket_error_no_memory`. 3.3.0 let the connector go with its
 * completion never called, whatever its deadline, and a coroutine that awaited it never resumed.
 *
 * @note **Completion ordering:** `on(event::io const &)` always unregisters the I/O
 *       watcher using `event._interface` *before* checking whether another path
 *       (e.g. deadline) already completed. Returning early *without* unregistering
 *       caused invalid-fd regressions on kqueue/epoll.
 *
 * @tparam Socket_ The socket class type to use for the connection. One of the program's own does not throw from
 *                 `connected()` or `handshake_status()`: that would end the program, as in 3.3.0. Its `n_connect()` may.
 * @tparam Func_ The callback function type that will be called on connection completion
 */
/**
 * @brief What a callback form of `connect()` / `starttls_connect()` takes as its completion: anything but a duration
 *        (since 3.4). A duration is the coroutine form's timeout -- `co_await
 *        connect<transport::stcp>(uri, 5s)` -- and must not make the callback form viable; anything else is a
 *        completion, and the connector refuses at compile time, naming the two shapes, one that takes neither
 *        `(Socket &&)` nor `(Socket &&, std::error_code const &)`.
 */
template <typename Func_>
concept completion_candidate = !detail::is_a_duration<std::remove_cvref_t<Func_>>;

template <typename Socket_, typename Func_, typename Negotiator_ = no_negotiation>
class connector : public std::enable_shared_from_this<connector<Socket_, Func_, Negotiator_>> {
    qb::detail::owned_callable_t<Func_> func_; /**< The completion, the connector's own */
    /// The call `deliver()` makes: with the error where the completion takes it, else with the socket alone.
    static constexpr bool takes_the_error  = std::is_invocable_v<Func_ &, Socket_ &&, std::error_code const &>;
    static constexpr bool takes_the_socket = std::is_invocable_v<Func_ &, Socket_ &&>;
    static_assert(takes_the_error || takes_the_socket, "a connect's completion takes (Socket &&) or (Socket &&, std::error_code const &)");
    // The guard is asked about that call; a completion of neither shape has its one refusal above.
    static_assert(
        std::conditional_t<takes_the_error, qb::detail::owns_callable<Func_, Socket_ &&, std::error_code const &>,
                           std::conditional_t<takes_the_socket, qb::detail::owns_callable<Func_, Socket_ &&>, std::true_type>>::value);
    Socket_ socket_; /**< Socket for the connection */
    uri     remote_; /**< URI of the remote endpoint */
    /** `qb::mono_now() + timeout` (`qb::detail::mono_deadline_after`); `qb::mono_time::max()`: none (not positive, or past the end). */
    const qb::mono_time deadline_;
    /** When false, disable TLS peer verification on a secure socket (opt-out). */
    bool verify_peer_{true};

    /** The addresses tried in order (Huly QB-164): given to the endpoint-list constructor, or resolved
     *  by `run()` from the URI in its family. Empty for an AF_UNIX remote, which has its one attempt. */
    std::vector<qb::io::endpoint> endpoints_;
    std::string                   host_;          ///< SNI / verification name for TLS, and the name logged
    bool                          listed_{false}; ///< the endpoints were given, not resolved from `remote_`
    std::size_t                   next_{0};       ///< index of the next endpoint to try
    bool                          own_fd_{true};  ///< the descriptor is the connector's to replace between attempts
    std::uint32_t                 attempt_{0};    ///< generation of the running attempt: a stale attempt timer finds another
    bool                          tcp_up_{false}; ///< the running attempt's TCP connect is up: what fails from here is final
    /// The connect's own error, of the attempt that ended the run: kept where the failure is met -- before the connector's
    /// own teardown, which may leave another (`disconnect()` is a `shutdown()`) -- and set as the thread's last error just
    /// before a failed completion is called.
    int             error_{0};
    std::error_code resolve_error_; ///< the resolver's answer when it gave no address to try

    /// A socket the connector can point at one address: `n_connect(endpoint)`. One without it (a custom
    /// socket type) resolves its URI itself and gets the single `n_connect(uri)` attempt it always had.
    static constexpr bool endpoint_capable = requires(Socket_ &s, qb::io::endpoint const &ep) { s.n_connect(ep); };

    bool                       completed_{false};
    bool                       deadline_armed_{false};
    bool                       failed_{false}; ///< no address is left to try: `error_` is the connect's, to be told
    IRegisteredKernelEvent    *io_iface_{nullptr};
    std::shared_ptr<connector> self_hold_;

    /// What the deadline's timer runs: the connector is held meanwhile, its completion may let its last owner go.
    struct deadline_passed {
        connector *self;
        void
        operator()() const {
            auto const hold = self->shared_from_this();
            hold->on_deadline();
        }
    };
    /// The same for an attempt's share of the deadline.
    struct attempt_share_passed {
        connector    *self;
        std::uint32_t generation;
        void
        operator()() const {
            auto const hold = self->shared_from_this();
            hold->on_attempt_deadline(generation);
        }
    };
    /// The connector's own timers: a connect that has ended leaves none on the loop. 3.3.0 left each there until its bound.
    std::optional<qb::io::async::ScopedTimeout<deadline_passed>>      deadline_timer_;
    std::optional<qb::io::async::ScopedTimeout<attempt_share_passed>> attempt_timer_;

    // STARTTLS / opportunistic-TLS state (only used when Negotiator_::enabled).
    using sphase = qb::io::async::detail::connector_phase;
    sphase      sphase_{sphase::connecting};
    Negotiator_ neg_{};

    /**
     * @brief Marks this connect attempt as finished for callback purposes.
     * @return true if this call is the first completion; false if already completed.
     */
    [[nodiscard]] bool
    mark_completed_once() noexcept {
        if (completed_)
            return false;
        completed_ = true;
        if (deadline_armed_)
            stop_timers();
        return true;
    }

    /// Nothing of an ended connect stays armed. The timer whose own function ends the connect is let go as the others:
    /// nothing of it is read once that function has returned. Called where the deadline was armed: no attempt has a timer
    /// before the deadline has its own, and a connect without one pays the test alone.
    void
    stop_timers() noexcept {
        deadline_timer_.reset();
        attempt_timer_.reset();
    }

    /**
     * @brief Invokes the user callback and releases the self-retention ref.
     * @private
     */
    void
    deliver(Socket_ &&s) {
        auto guard = std::exchange(self_hold_, nullptr);
        // A completion that takes the error is handed it -- preferred where a callable accepts both shapes --: the code
        // `failure_code()` composes, the awaiters' `error()` the same. The one-argument form reads
        // the thread's error, set as it always was.
        if constexpr (takes_the_error) {
            const std::error_code code = s.is_open() ? std::error_code{} : failure_code(s); // never empty for a failure
            func_(std::move(s), code);
        } else
            func_(std::move(s));
    }

    /// The connect's own error, typed -- the ONE function both a two-argument completion and the awaiters read: what TLS
    /// recorded for a handshake or a setup that failed; else the resolver's answer for no address to try; else the
    /// system's error of the attempt that ended the run, never 0 (`told_error()`).
    [[nodiscard]] std::error_code
    failure_code(Socket_ const &failed) const noexcept {
        if constexpr (qb::io::async::detail::keeps_tls_record<Socket_>) {
            if (std::error_code const recorded = qb::io::async::detail::tls_record(failed).tls_failure())
                return recorded;
        }
        if (resolve_error_)
            return resolve_error_;
        return {told_error(), std::system_category()};
    }

    /// Whether the step's -1 was a TLS setup the socket refused before any handshake -- its record says so (a step's
    /// connect clears it first): final, as a handshake's failure is, the next address presenting the same context, and
    /// its connect clearing the record (Huly QB-1284).
    [[nodiscard]] bool
    refused_its_tls_setup() const noexcept {
        if constexpr (qb::io::async::detail::keeps_tls_record<Socket_>)
            return static_cast<bool>(qb::io::async::detail::tls_record(socket_).tls_failure());
        else
            return false;
    }

    /// `error_` as a failure tells it: ECONNABORTED for one whose call set no error -- a step's -1 with the thread's error
    /// still 0, which no call of qb's makes (each sets its own) and a socket type of one's own may. Never 0: an
    /// `std::error_code` of 0 reads as success, its message as "Undefined error: 0", and the one-argument form's caller
    /// read a failed connect with no error at all (Huly QB-1284). ECONNABORTED is the connector's word for a connect it
    /// ended with no error of a call -- a STARTTLS negotiation's refusal (`failed_with_the_last_error()`) --: the connect
    /// was given up here, not refused by a peer or a route.
    [[nodiscard]] int
    told_error() const noexcept {
        return error_ != 0 ? error_ : ECONNABORTED;
    }

    /**
     * @brief Listener-teardown reclaim hook for the in-flight connect's io watcher.
     * @details Registered as the watcher's `_destroy_owner` (see arm_io). When the event loop
     *          is torn down (`listener::clear()` / `~listener`) while a connect is still in
     *          flight, clear() invokes this to break the self-hold that would otherwise orphan
     *          the connector, its captured completion callback, and the half-open socket fd.
     *          The watcher is already detached by clear(); listener::release() frees its wrapper via
     *          the `_detached_by_clear` path, and dropping the self-ref reclaims the connector.
     * @private
     */
    static void
    on_listener_teardown(void *p) noexcept {
        auto *self = static_cast<connector *>(p);
        if (self->io_iface_ != nullptr) {
            listener::release(self->io_iface_);
            self->io_iface_ = nullptr; // null before the connector is destroyed below
        }
        self->self_hold_.reset(); // last strong ref -> reclaim the connector + its callback
    }

    /// Ends the connection of a connect that failed, its watcher released. One this side ended by a TLS alert -- it refused the
    /// server -- goes to the loop, which closes it after the server, as an io object's does: the server can read the alert
    /// (Huly QB-1426). Any other is shut down, and closes with the connector.
    void
    end_connection() noexcept {
        if constexpr (qb::io::async::detail::tls_transport<Socket_>) {
            if (qb::io::async::detail::ended_by_alert(socket_))
                return qb::io::async::detail::end_transport(socket_, true, true, qb::io::async::detail::default_linger, true);
        }
        socket_.disconnect();
    }

    void
    deliver_failure() {
        end_connection();
        if (mark_completed_once())
            deliver_failed();
    }

    /**
     * @brief Invokes the user callback with a failed connect: a socket that is NEVER open -- as the empty one it always
     *        was -- and carries what TLS recorded of a handshake that failed (`tls_failure()`, `tls_failure_message()`),
     *        the connect's own error the thread's last error.
     * @private
     */
    void
    deliver_failed() {
        Socket_ failed{};
        if constexpr (qb::detail::on_tls_socket<Socket_>)
            qb::detail::tls_part(failed).carry_failure_(socket_);
        qb::io::socket::set_last_errno(told_error());
        deliver(std::move(failed));
    }

    /// The error of a descriptor the connector cannot watch, or its loop refused: what asking it answers -- EBADF
    /// (WSAENOTSOCK on Windows), or ENOMEM for one the backend could not watch --, as the io layer tells such an end.
    [[nodiscard]] int
    refused_descriptor_error() noexcept {
        return ::qb::io::async::detail::set_killed_error(static_cast<unsigned long long>(socket_.native_handle()));
    }

    /// The connect's own error from the thread's, right after a call that documents its error (every site)
    /// -- the TLS marker, a socket error --, or `fallback` when it left none (a negotiation's refusal).
    void
    failed_with_the_last_error(int fallback = ECONNABORTED) noexcept {
        const int error = qb::io::socket::get_last_errno();
        error_          = error != 0 && !socket_no_error(error) ? error : fallback;
    }

    // Deliver a connect failure known at once -- a synchronous one, or a deadline already past when an attempt arms it
    // (Huly QB-1200) -- on the next event-loop turn instead of inline. n_connect() can fail synchronously — notably on
    // Windows, where a non-blocking connect to a closed loopback port reports the refusal right away rather than deferring
    // it via WSAEWOULDBLOCK — and delivering the failure inline re-enters the caller (e.g. a client that pushes a request
    // from inside its own disconnect/failure handler, which then re-enters that handler and drops work queued during the
    // current pass). `async::defer()` posts it to the tail of the current loop turn, so the completion callback is never
    // invoked re-entrantly from run(), exactly matching the POSIX path where a non-blocking connect goes EINPROGRESS and
    // the result is reported from the loop (EV_WRITE / deadline). A deferral refused its memory throws: out of run() to the
    // program, on the loop to `go_on()`, which tells the failure there and then.
    void
    deliver_failure_deferred() {
        failed_ = true;
        // Bind the connector's lifetime to the deferred callback via a STRONG capture — NOT
        // self_hold_ + a weak capture. This path arms no io watcher, so it installs no
        // on_listener_teardown reclaim hook (that lives in arm_io). A self_hold_ self-cycle + weak
        // capture would LEAK if the deferred callback is dropped by listener::clear()/~listener before
        // it runs: the callback never fires, so the cycle is never broken. With a strong capture the
        // connector lives exactly as long as the deferred callback — firing delivers then releases it;
        // teardown clearing the defer queue (and its captured shared_ptr) also releases it. Either way
        // the connector + its captured completion callback are reclaimed; no leak.
        //
        // The capture TAKES OVER the self-hold an earlier attempt's watcher armed (Huly QB-873): that
        // watcher is gone -- the TCP connect failed on its readiness, was refused at once on a later
        // address, or its deadline had passed when it was armed -- and with it the teardown hook that
        // broke the hold, so a hold left set outlives the dropped callback just the same.
        auto self = self_hold_ ? std::exchange(self_hold_, nullptr) : this->shared_from_this();
        qb::io::async::defer([self = std::move(self)]() { self->deliver_failure(); });
    }

    enum class finalize_result { done, pending, failed };

    [[nodiscard]] bool
    arm_io(int events) {
        if (!socket_.is_open() || socket_.native_handle() < 0)
            return false;

        if (!self_hold_)
            self_hold_ = this->shared_from_this();

        if (io_iface_)
            return true;

        auto &io_ev = listener::current.registerEvent<event::io>(*this, socket_.native_handle(), events);
        io_iface_   = io_ev._interface;
        // Make the watcher loop-owned: if the loop is torn down before this connect completes,
        // clear() reclaims the connector through on_listener_teardown instead of leaking the
        // self-held connector + callback + half-open fd.
        io_iface_->set_owner(this, &connector::on_listener_teardown);
        io_ev.start();
        return true;
    }

    void
    arm_deadline() {
        if (deadline_ == qb::mono_time::max() || deadline_armed_)
            return;
        deadline_armed_           = true;
        const qb::duration remain = deadline_ - qb::mono_now();
        if (remain <= qb::duration::zero()) { // past already when the attempt arms it (Huly QB-1200): it fails now, from the loop
            listener::release(std::exchange(io_iface_, nullptr)); // no completion can follow the deadline's
            error_ = ETIMEDOUT;
            return deliver_failure_deferred();
        }
        deadline_timer_.emplace(deadline_passed{this}, remain);
    }

    [[nodiscard]] finalize_result
    finalize_transport_connect() noexcept {
        if constexpr (requires(Socket_ &s) {
                          { s.handshake_status() } -> std::same_as<int>;
                      }) {
            const auto status = socket_.handshake_status();
            if (status > 0)
                return finalize_result::done;
            if (status == 0)
                return finalize_result::pending;
            return finalize_result::failed;
        } else if constexpr (std::is_same_v<decltype(std::declval<Socket_ &>().connected()), int>) {
            return socket_.connected() == 0 ? finalize_result::done : finalize_result::failed;
        } else {
            socket_.connected();
            return finalize_result::done;
        }
    }

    /// What a pending handshake waits on: the ONE direction OpenSSL's last step blocked on. Both would spin -- a
    /// connected socket is always writable, so a level-triggered write watch on a handshake that waits for the
    /// server's flight fires on every loop pass until it arrives (Huly QB-301). A socket that cannot say keeps both.
    [[nodiscard]] int
    pending_handshake_events() const noexcept {
        if constexpr (requires(Socket_ const &s) {
                          { s.handshake_wants_write() } -> std::same_as<bool>;
                      })
            return socket_.handshake_wants_write() ? EV_WRITE : EV_READ;
        else
            return EV_READ | EV_WRITE;
    }

    /// Whether the TCP connect just made reached the socket ITSELF -- the system gave it, as its local port, the port of the
    /// server of this machine it tries, which is down --: undone, a refusal (`socket::refuse_self_connection()`).
    [[nodiscard]] bool
    reached_itself() {
        return qb::io::socket::refuse_self_connection(socket_.native_handle(),
                                                      endpoints_.empty() ? remote_.u_port() : endpoints_[next_ - 1].port());
    }

    /// Closes the socket that reached itself, its watcher released: without a shutdown, which would keep the port.
    void
    close_what_reached_itself() {
        if constexpr (requires { socket_.close(QB_SD_NONE); })
            socket_.close(QB_SD_NONE);
    }

    /// Start one TCP connect: the next endpoint, or the remote URI itself when there is no list (an AF_UNIX
    /// remote, or a socket that resolves its URI itself). Returns `n_connect`'s result; the errno is the
    /// caller's to read.
    int
    connect_step() {
        if constexpr (Negotiator_::enabled) {
            auto &raw = static_cast<qb::io::tcp::socket &>(socket_); // the TLS state waits for the negotiation
            return endpoints_.empty() ? raw.n_connect(remote_) : raw.n_connect(endpoints_[next_ - 1]);
        } else if constexpr (endpoint_capable) {
            if (endpoints_.empty())
                return socket_.n_connect(remote_);
            auto const &ep = endpoints_[next_ - 1];
            if constexpr (requires(Socket_ &s, qb::io::endpoint const &e, std::string const &h) { s.n_connect(e, h); })
                return socket_.n_connect(ep, host_); // TLS: the client state, with SNI and verification for `host_`
            else
                return socket_.n_connect(ep);
        } else {
            return socket_.n_connect(remote_);
        }
    }

    /// Arm the running attempt's share of the deadline, when an address is left after it.
    void
    arm_attempt_deadline() {
        if (deadline_ == qb::mono_time::max() || endpoints_.empty() || !own_fd_)
            return;
        const std::size_t left = endpoints_.size() - next_ + 1; // this attempt and the ones after it
        if (left <= 1)
            return;
        const qb::duration remaining = deadline_ - qb::mono_now();
        const qb::duration budget    = qb::io::tcp::connect_attempt_budget(remaining, left);
        if (budget >= remaining)
            return; // the whole deadline is this attempt's anyway
        attempt_timer_.emplace(attempt_share_passed{this, attempt_}, budget);
    }

    /**
     * @brief Try addresses until one connects, or one is in progress (its completion comes back through
     *        `on()`); deliver the failure when none is left.
     * @details An address refused at once leaves its place to the next. Between two attempts the descriptor
     *          is closed -- a failed connect leaves it unusable -- unless it was handed over open, in which
     *          case that one attempt is all there is.
     */
    void
    start_next() {
        for (;;) {
            if (completed_)
                return;
            if (!endpoints_.empty()) {
                if (next_ >= endpoints_.size())
                    break;
                if (next_ > 0) {
                    if (!own_fd_)
                        break;
                    socket_.disconnect();
                    if constexpr (requires { socket_.close(); })
                        socket_.close(); // a failed connect leaves the descriptor unusable: the next attempt opens its own
                }
                ++next_;
            } else if (attempt_ > 0) {
                break; // AF_UNIX: the one attempt
            }
            ++attempt_;
            tcp_up_ = false;
            // The step's own -1 decides, with the error the step set: the thread's error is cleared before it, so that a
            // would-block read after it is the step's (its connect under way), never one an earlier call of the thread
            // left -- a socket on which no connect was made was watched until the deadline, or for ever with none (Huly
            // QB-1284). Nor is a socket that never began a connect watched: under epoll a TCP socket in that state polls
            // writable and hung up (Linux's tcp_poll() for TCP_CLOSE), its SO_ERROR 0, and would be handed over connected.
            qb::io::socket::set_last_errno(0);
            const int ret = connect_step();
            const int err = qb::io::socket::get_last_errno();
            if constexpr (Negotiator_::enabled) {
                if (ret && !qb::io::socket::connect_in_progress(err)) {
                    QB_LOG_DEBUG("STARTTLS connect to " << host_ << " refused at once err=" << err);
                    error_ = err;
                    continue;
                }
                sphase_ = ret ? sphase::connecting : sphase::negotiating;
                if (arm_io(EV_WRITE)) {
                    arm_deadline();
                    arm_attempt_deadline();
                    return;
                }
                error_ = refused_descriptor_error(); // connected or under way, and no watcher for its descriptor
                continue;
            } else {
                if (!ret) {
                    switch (finalize_transport_connect()) {
                        case finalize_result::done:
                            if (!mark_completed_once())
                                return;
                            QB_LOG_DEBUG("Connected directly to " << host_);
                            deliver(std::move(socket_));
                            return;
                        case finalize_result::pending:
                            if (arm_io(pending_handshake_events())) {
                                tcp_up_ = true;
                                arm_deadline();
                                return; // the TCP part is done: no attempt timer, what follows is final
                            }
                            error_ = refused_descriptor_error(); // a handshake under way with no watcher for its descriptor
                            break;
                        case finalize_result::failed:
                            failed_with_the_last_error(); // the handshake's own, before any teardown
                            QB_LOG_DEBUG("Failed to finalize direct connect to " << host_);
                            break;
                    }
                    ++attempt_;
                    deliver_failure_deferred(); // past the TCP connect: final
                    return;
                }
                const bool under_way = qb::io::socket::connect_in_progress(err); // on POSIX a would-block is a refusal
                if (under_way && arm_io(EV_WRITE)) {
                    arm_deadline();
                    arm_attempt_deadline();
                    return;
                }
                error_ = under_way ? refused_descriptor_error() : err; // no watcher for its descriptor, or refused at once
                QB_LOG_DEBUG("Failed to connect to " << host_ << " err=" << err);
                if (refused_its_tls_setup()) [[unlikely]] {
                    ++attempt_;
                    deliver_failure_deferred(); // final: the next address would present the same context
                    return;
                }
            }
        }
        ++attempt_;
        deliver_failure_deferred();
    }

    /**
     * @brief `start_next()` from the loop, where nobody is left to throw to: what it throws ends the connect, told once
     *        (Huly QB-1392).
     * @details A failure whose deferral was refused is told here and now, with its own error: the caller is the loop's
     *          dispatch, not `run()`, and the completion re-enters nothing. Anything else -- the watcher of the next
     *          address's descriptor or its timer refused, a step of a socket type of the program's own that throws -- is
     *          the connect's failure: the want of memory, else ECONNABORTED. The completion is called past the `catch`, as
     *          every completion is, with no exception being handled; the connector is held until it has returned.
     */
    void
    go_on() {
        auto const hold  = this->shared_from_this();
        int        error = qb::io::socket_error_no_memory;
        try {
            return start_next();
        } catch (std::bad_alloc const &) {
            if (completed_)
                throw; // the completion's own, of a connect made at once: the loop contains it, as any handler's
        } catch (...) {
            if (completed_)
                throw;
            ::qb::io::async::detail::log_handler_exception("a connect's next step", "the connect fails");
            error = ECONNABORTED;
        }
        listener::release(std::exchange(io_iface_, nullptr));
        if (!failed_)
            error_ = error;
        deliver_failure();
    }

public:
    /**
     * @brief Constructs a connector and stores parameters (does not connect yet).
     * @param func Callback invoked exactly once with the connected socket, or a socket never open (see the class note)
     * @param remote Remote URI
     * @param timeout_sec Connection deadline in seconds from construction, on the monotonic clock (`qb::mono_now()`);
     *                    `0` -- or less, or past the clock's end -- means no deadline timer (wait indefinitely for writability).
     */
    connector(Func_ &&func, uri remote, double timeout_sec, bool verify_peer = true)
        : func_(qb::detail::to_own<Func_>(func))
        , remote_(std::move(remote))
        , deadline_(qb::detail::mono_deadline_after(timeout_sec))
        , verify_peer_(verify_peer)
        , host_(remote_.host()) {}

    /**
     * @brief Constructs a connector with an existing socket (does not connect yet).
     * @param func Callback invoked exactly once on completion
     * @param existing Socket to use (moved from)
     * @param remote Remote URI
     * @param timeout_sec Same semantics as the other constructor
     * @param verify_peer When false, disables TLS peer verification (secure sockets only).
     */
    connector(Func_ &&func, Socket_ &&existing, uri remote, double timeout_sec, bool verify_peer = true)
        : func_(qb::detail::to_own<Func_>(func))
        , socket_(std::move(existing))
        , remote_(std::move(remote))
        , deadline_(qb::detail::mono_deadline_after(timeout_sec))
        , verify_peer_(verify_peer)
        , host_(remote_.host()) {}

    /**
     * @brief Constructs a connector over a list of endpoints, tried in order (since 3.3; does not connect yet).
     * @param func Callback invoked exactly once on completion
     * @param endpoints Addresses to try, in order; an empty list completes with a failure
     * @param host Name for TLS (SNI and certificate verification); ignored by a plain socket
     * @param timeout_sec Same semantics as the other constructors: the whole connect's deadline
     * @param verify_peer When false, disables TLS peer verification (secure sockets only).
     */
    connector(Func_ &&func, std::vector<qb::io::endpoint> endpoints, std::string host, double timeout_sec, bool verify_peer = true)
        : func_(qb::detail::to_own<Func_>(func))
        , deadline_(qb::detail::mono_deadline_after(timeout_sec))
        , verify_peer_(verify_peer)
        , endpoints_(std::move(endpoints))
        , host_(std::move(host))
        , listed_(true) {
        static_assert(endpoint_capable, "connecting over an endpoint list needs a socket with n_connect(endpoint)");
    }

    /**
     * @brief The endpoint-list constructor with an existing socket (since 3.3; does not connect yet).
     * @details The socket is moved in -- one built from a `qb::io::ssl::Context` carries its TLS policy. A
     *          socket that is not open yet falls back through the list; one already open gets the first
     *          address only (see the class note).
     */
    connector(Func_ &&func, Socket_ &&existing, std::vector<qb::io::endpoint> endpoints, std::string host, double timeout_sec,
              bool verify_peer = true)
        : func_(qb::detail::to_own<Func_>(func))
        , socket_(std::move(existing))
        , deadline_(qb::detail::mono_deadline_after(timeout_sec))
        , verify_peer_(verify_peer)
        , endpoints_(std::move(endpoints))
        , host_(std::move(host))
        , listed_(true) {
        static_assert(endpoint_capable, "connecting over an endpoint list needs a socket with n_connect(endpoint)");
    }

    /**
     * @brief Resolves the remote when it is a host name, then starts the first attempt.
     * @details Each attempt runs `n_connect` and either completes at once, registers `EV_WRITE` (and the
     *          deadlines), or -- refused at once -- leaves its address for the next (see the class note).
     */
    void
    run() try {
        QB_LOG_DEBUG("Started async connect to " << host_);
        // The record of an earlier connection: a STARTTLS connect reaches the socket at its upgrade.
        if constexpr (qb::detail::on_tls_socket<Socket_>)
            qb::detail::tls_part(socket_).begin_connect_();
        // Apply the TLS verification policy before the (non-blocking) connect so
        // it is in effect when the handshake starts. No-op for plain sockets.
        if constexpr (requires { socket_.set_insecure(); }) {
            if (!verify_peer_)
                socket_.set_insecure();
        }
        own_fd_                 = !socket_.is_open();
        const bool by_endpoints = listed_ || ((endpoint_capable || Negotiator_::enabled) && remote_.af() != AF_UNIX);
        if (by_endpoints && !listed_)
            endpoints_ = qb::io::tcp::resolve_endpoints(remote_.af(), host_, remote_.u_port(), resolve_error_);
        if (by_endpoints && endpoints_.empty()) {
            QB_LOG_DEBUG("No address to connect to for " << host_);
            // No address to try: the resolver's answer kept, typed; the thread's error a system
            // value -- an `EAI_*` code cannot travel in errno (on macOS EAI_NONAME is 8, ENOEXEC): EAI_SYSTEM's error, or
            // on Windows the resolver's own, else EADDRNOTAVAIL (3.3.0 told none of its own); a list given empty, EADDRNOTAVAIL.
            error_ = resolve_error_ && resolve_error_.category() == std::system_category() ? resolve_error_.value() : EADDRNOTAVAIL;
            deliver_failure_deferred();
            return;
        }
        start_next();
    } catch (...) {
        // Startup may throw after arm_io retained this connector, or after its
        // watcher was published but before a deadline timer could be allocated.
        // Keep this object alive while breaking retention and unwinding its IO.
        auto rollback_hold = std::move(self_hold_);
        completed_         = true;
        if (deadline_armed_)
            stop_timers();
        if (auto *interface = std::exchange(io_iface_, nullptr))
            listener::release(interface);
        // Also clean up after a throwing inline completion. A socket moved to
        // that completion is empty here and must remain owned by its recipient.
        socket_.disconnect();
        throw;
    }

    /**
     * @brief I/O event handler when the socket becomes writable (connect completion).
     * @param event The I/O event (must unregister `event._interface` here, always).
     */
    void
    on(event::io const &event) {
        if constexpr (Negotiator_::enabled) {
            on_starttls(event);
            return;
        }
        // Once the TCP connect is up, every event is the TLS handshake's, and so is any error: SO_ERROR is read for
        // the connect only. Read again, a reset the peer sends during the handshake took the attempt for a failed TCP
        // connect and moved on to the next address (Huly QB-164).
        // The loop's kill is three bits -- EV_ERROR with EV_READ and EV_WRITE, its watcher stopped (fd_kill): never a
        // readiness, whatever SO_ERROR reads of a connect still under way (Huly QB-1284; 3.3.0 took it for connected).
        int        err    = 0;
        const bool killed = ::qb::io::async::detail::killed_by_its_loop(event._revents);
        if (killed)
            err = refused_descriptor_error(); // what asking the descriptor answers
        else if (!tcp_up_ && socket_.template get_optval<int>(SOL_SOCKET, SO_ERROR, err))
            err = refused_descriptor_error(); // its error unreadable
        const bool itself = !killed && !tcp_up_ && !err && reached_itself();
        if (itself)
            err = ECONNREFUSED;

        if (!killed && (tcp_up_ || !err || err == EISCONN)) {
            if (!tcp_up_) {
                tcp_up_ = true;
                ++attempt_; // the TCP connect is up: what follows is final, an attempt timer must not move on
            }
            switch (finalize_transport_connect()) {
                case finalize_result::done:
                    listener::release(event._interface);
                    io_iface_ = nullptr;
                    if (!mark_completed_once())
                        return;
                    QB_LOG_DEBUG("Connected async to " << host_);
                    deliver(std::move(socket_));
                    return;
                case finalize_result::pending:
                    static_cast<event::io &>(const_cast<event::io &>(event)).set(pending_handshake_events());
                    return;
                case finalize_result::failed:
                    failed_with_the_last_error(); // the handshake's own, before the teardown below
                    break;
            }
            // Past the TCP connect (the TLS handshake): final -- the next address would present the same server.
            listener::release(event._interface);
            io_iface_ = nullptr;
            end_connection();
            if (!mark_completed_once())
                return;
            QB_LOG_DEBUG("Failed to finalize the connect to " << host_);
            deliver_failed();
            return;
        }

        error_ = err;
        if (tcp_up_) { // killed past the TCP connect (the TLS handshake): final, as a handshake that failed
            socket_.disconnect();
            listener::release(event._interface);
            io_iface_ = nullptr;
            if (mark_completed_once())
                deliver_failed();
            return;
        }
        // The TCP connect failed: the next address, if there is one.
        listener::release(event._interface);
        io_iface_ = nullptr;
        if (itself)
            close_what_reached_itself();
        QB_LOG_DEBUG("Async connect to " << host_ << " (address " << next_ << "/" << endpoints_.size() << ") failed err=" << err);
        go_on();
    }

    /**
     * @brief Deadline handler: unregister the write watcher if still registered,
     *        close the socket, and complete with failure if still the first completion.
     */
    void
    on_deadline() {
        ++attempt_; // an attempt timer still pending finds another generation
        if (io_iface_) {
            listener::release(io_iface_);
            io_iface_ = nullptr;
        }
        error_ = ETIMEDOUT; // the connect's own: its deadline, whatever the attempt met
        socket_.disconnect();

        if (!mark_completed_once())
            return;

        QB_LOG_DEBUG("Async connect deadline for " << host_);
        deliver_failed();
    }

    /**
     * @brief One attempt's share of the deadline elapsed (`tcp::connect_attempt_budget`): its address is
     *        given up and the next is tried. Ignored when another attempt, or the end, came first.
     */
    void
    on_attempt_deadline(std::uint32_t const generation) {
        if (generation != attempt_ || completed_)
            return;
        if (io_iface_) {
            listener::release(io_iface_);
            io_iface_ = nullptr;
        }
        QB_LOG_DEBUG("Async connect to " << host_ << " (address " << next_ << "/" << endpoints_.size()
                                         << ") did not answer within its share of the deadline");
        error_ = ETIMEDOUT; // its attempt's, told if no address after it answers otherwise
        go_on();
    }

    // =========================================================================
    // STARTTLS / opportunistic-TLS state machine
    //
    // Only instantiated when Negotiator_::enabled. Reuses the connector's existing
    // watcher (arm_io), deadline (arm_deadline/on_deadline), self-hold lifetime,
    // and TLS handshake pump (finalize_transport_connect). The flow is:
    //   tcp connect (cleartext) -> negotiate (negotiator owns the wire format)
    //     -> on "upgrade": init_client() + drive the handshake to completion
    //     -> on "keep_plaintext": deliver the cleartext socket
    //     -> on "fail": abort.
    // =========================================================================

    /// SNI / verification hostname for the TLS upgrade (the remote URI host, or the endpoint list's name).
    std::string
    starttls_host() const {
        return host_;
    }

    /// Unregister the watcher and deliver exactly once (success -> the socket,
    /// failure -> a socket never open, `deliver_failed()`). Mirrors the classic on()/on_deadline().
    void
    finish_starttls(event::io const &event, bool ok) {
        listener::release(event._interface);
        io_iface_ = nullptr;
        if (!ok)
            end_connection();
        if (!mark_completed_once())
            return;
        if (ok)
            deliver(std::move(socket_));
        else
            deliver_failed();
    }

    void
    on_starttls(event::io const &event) {
        auto &mutable_event = const_cast<event::io &>(event);
        int   err           = 0;
        // The loop's kill is three bits -- EV_ERROR with EV_READ and EV_WRITE, its watcher stopped -- in every phase: a
        // failure, never a readiness (Huly QB-1284). Its error, or one unreadable: what asking the descriptor answers.
        const bool killed = ::qb::io::async::detail::killed_by_its_loop(event._revents);
        bool       itself = false;
        if (killed || socket_.template get_optval<int>(SOL_SOCKET, SO_ERROR, err) || (err && err != EISCONN)
            || (sphase_ == sphase::connecting && (itself = reached_itself()))) {
            error_ = itself ? ECONNREFUSED : !killed && err != 0 ? err : refused_descriptor_error();
            if (sphase_ == sphase::connecting) { // the TCP connect itself failed: the next address, if any
                listener::release(event._interface);
                io_iface_ = nullptr;
                if (itself)
                    close_what_reached_itself();
                QB_LOG_DEBUG("STARTTLS connect to " << host_ << " failed err=" << err);
                go_on();
                return;
            }
            finish_starttls(event, false);
            return;
        }

        if (sphase_ == sphase::connecting)
            sphase_ = sphase::negotiating; // TCP connect just completed
        ++attempt_;                        // past the TCP connect: final, an attempt timer must not move on

        if (sphase_ == sphase::negotiating) {
            // The negotiator makes its own calls: the thread's error is cleared before each step, so that what a `fail`
            // leaves there is its own failing call's -- never an earlier call's, another connection's, a sleep's
            // (the concept's contract says it).
            qb::io::socket::set_last_errno(0);
            starttls_action next  = starttls_action::fail;
            bool            threw = false;
            int             error = 0;
            try {
                next = neg_.advance(static_cast<qb::io::tcp::socket &>(socket_), event._revents);
            } catch (...) {
                // Contained here, not by the loop: the watcher is still armed and the connect not answered (Huly QB-1353).
                // It is a `fail`, told its own failing call's error if there is one: kept across the log line.
                threw = true;
                error = qb::io::socket::get_last_errno();
                ::qb::io::async::detail::log_handler_exception("a STARTTLS negotiator's advance()", "the connect fails");
            }
            if (threw) // past the block: the exception ends with it, and its end may write the thread's error (Huly QB-1364)
                qb::io::socket::set_last_errno(error);
            switch (next) {
                case starttls_action::want_write:
                    mutable_event.set(EV_WRITE);
                    return;
                case starttls_action::want_read:
                    mutable_event.set(EV_READ);
                    return;
                case starttls_action::keep_plaintext:
                    finish_starttls(event, true); // deliver the cleartext socket as-is
                    return;
                case starttls_action::fail:
                    failed_with_the_last_error(ECONNABORTED); // its own call's error, else a refusal by decision
                    finish_starttls(event, false);
                    return;
                case starttls_action::upgrade:
                    // The connector's own name: a copy could be refused its memory (Huly QB-1392).
                    if (socket_.init_client(host_) != 0) {
                        failed_with_the_last_error(ECONNABORTED); // the refused setup's marker (its record says why)
                        finish_starttls(event, false);
                        return;
                    }
                    sphase_ = sphase::handshaking;
                    break; // fall through and pump the handshake immediately
            }
        }

        if (sphase_ == sphase::handshaking) {
            switch (finalize_transport_connect()) {
                case finalize_result::done:
                    finish_starttls(event, true);
                    return;
                case finalize_result::pending:
                    mutable_event.set(pending_handshake_events());
                    return;
                case finalize_result::failed:
                    failed_with_the_last_error(); // the handshake's own, before the teardown
                    finish_starttls(event, false);
                    return;
            }
        }
    }
};

/**
 * @brief Initiates an asynchronous TCP connection
 *
 * Allocates a `std::shared_ptr<connector>` and calls `run()`. The connector stays
 * alive until the user callback runs (including across `n_connect` in progress).
 *
 * @tparam Socket_ The socket class type to use for the connection
 * @tparam Func_ The callback function type that will be called on connection completion
 * @param remote URI of the remote endpoint to connect to
 * @param func Called once when the connect completes: with the connected socket, or with one never open (`connector`:
 *             the thread's last error, a TLS handshake's `tls_failure()`). The connector owns it (since 3.4): a temporary
 *             and a `std::move(cb)` are moved in, a name is copied, and `std::ref(cb)` shares the caller's own, which must
 *             then outlive the answer. A name whose copy may not be the same callable does not compile -- a `mutable`
 *             lambda with a capture, a `std::function`, a class that does not copy, that shares itself, that may be a base
 *             of the object --, and the message says what to write. A copy does not see what the program changes in its
 *             own object after this call; what no trait can see is said in qb/utility/owned_callable.h
 * @param timeout Connection timeout as a qb::duration. Zero means no deadline.
 * @param verify_peer For secure transports, whether to verify the server
 *                    certificate chain + hostname (default `true`, secure).
 *                    Pass `false` only for trusted/self-signed channels.
 */
// `requires completion_candidate<Func_>` is LOAD-BEARING, not decoration (the starttls_connect
// overloads carry it too). `Socket_` is not deducible, so the moment a caller
// writes the documented coroutine form WITH an explicit transport and a timeout —
// `co_await connect<qb::io::transport::stcp>(uri, 5s)` — this overload also becomes viable:
// `Func_` deduces to `std::chrono::seconds` (an EXACT match), beating the coroutine overload's
// `qb::duration` parameter (a chrono conversion). It then wins overload resolution and the build
// dies deep inside `connector<transport::stcp, std::chrono::seconds>`. Constraining `Func_` to
// anything but a duration removes this overload from that contest (since 3.4: a callable of the
// wrong shape then meets the connector's static_assert, which names the two shapes), so the
// coroutine factory is selected as documented. No test caught it because the tests only ever call
// `connect(uri, timeout)` without an explicit template argument (where `Socket_` is non-deducible
// and this overload is already excluded).
template <typename Socket_, typename Func_>
requires completion_candidate<Func_>
void
connect(uri const &remote, Func_ &&func, qb::duration timeout = qb::duration::zero(), bool verify_peer = true) {
    auto op = std::make_shared<connector<Socket_, Func_>>(std::forward<Func_>(func), remote, qb::detail::to_ev_seconds(timeout), verify_peer);
    QB_LOG_DEBUG("Connector: Initializing for " << remote.source());
    op->run();
}

/**
 * @brief Initiates an asynchronous TCP connection using an existing socket
 *
 * Same as `connect(uri, func, timeout)` but moves an existing `Socket_` into the
 * connector before `n_connect`.
 *
 * @tparam Socket_ The socket class type to use for the connection
 * @tparam Func_ The callback function type that will be called on connection completion
 * @param existing_socket Existing socket (moved from)
 * @param remote URI of the remote endpoint to connect to
 * @param func Callback function to call when connection completes
 * @param timeout Connection timeout as a qb::duration. Zero means no deadline.
 */
// Same constraint as the uri-first overload above — see its note. Keeping BOTH callback
// overloads constrained is what stops the family from drifting apart again.
template <typename Socket_, typename Func_>
requires completion_candidate<Func_>
void
connect(Socket_ &&existing_socket, uri const &remote, Func_ &&func, qb::duration timeout = qb::duration::zero(), bool verify_peer = true) {
    auto op = std::make_shared<connector<Socket_, Func_>>(std::forward<Func_>(func), std::move(existing_socket), remote,
                                                          qb::detail::to_ev_seconds(timeout), verify_peer);
    QB_LOG_DEBUG("Connector: Initializing with existing socket for " << remote.source());
    op->run();
}

/**
 * @brief Initiates an asynchronous TCP connection to the first of `endpoints` that answers (since 3.3)
 *
 * The addresses are tried in order, exactly as the connector falls back through the ones a host name
 * resolves to (see `connector`): a refused, unrouted or silent address is closed and the next is tried,
 * each within its share of `timeout`; a TLS failure is final. The form for a caller that resolved the
 * name itself -- on the offload pool (`co_await offload(...)` around `qb::io::socket::resolve`), from a
 * cache, from service discovery.
 *
 * @tparam Socket_ The socket class type to use for the connection
 * @tparam Func_ The callback function type, invoked once with the connected socket or one never open (`connector`)
 * @param endpoints Addresses to try, in order; an empty list completes with a failure
 * @param host Name for TLS -- SNI and certificate verification; ignored by a plain socket
 * @param func Callback function to call when connection completes
 * @param timeout The whole connect's deadline (`0` = none: each attempt waits as long as the system does)
 * @param verify_peer For secure transports, whether to verify the server certificate chain + `host`
 */
// Constrained like the uri overloads, for the same reason (see the note on the first one).
template <typename Socket_, typename Func_>
requires completion_candidate<Func_>
void
connect(std::vector<qb::io::endpoint> endpoints, std::string host, Func_ &&func, qb::duration timeout = qb::duration::zero(),
        bool verify_peer = true) {
    auto op = std::make_shared<connector<Socket_, Func_>>(std::forward<Func_>(func), std::move(endpoints), std::move(host),
                                                          qb::detail::to_ev_seconds(timeout), verify_peer);
    QB_LOG_DEBUG("Connector: Initializing over an endpoint list");
    op->run();
}

/**
 * @brief The endpoint-list connect with an existing socket (since 3.3)
 *
 * As `connect(endpoints, host, func, ...)`, with `existing_socket` moved into the connector first -- a
 * secure socket built from a `qb::io::ssl::Context` (custom trust, client certificate) keeps its policy.
 * A socket not open yet falls back through the list; one already open gets the first address only: its
 * descriptor may carry options a fresh one would not.
 */
template <typename Socket_, typename Func_>
requires completion_candidate<Func_>
void
connect(Socket_ &&existing_socket, std::vector<qb::io::endpoint> endpoints, std::string host, Func_ &&func,
        qb::duration timeout = qb::duration::zero(), bool verify_peer = true) {
    auto op = std::make_shared<connector<Socket_, Func_>>(std::forward<Func_>(func), std::move(existing_socket), std::move(endpoints),
                                                          std::move(host), qb::detail::to_ev_seconds(timeout), verify_peer);
    QB_LOG_DEBUG("Connector: Initializing with existing socket over an endpoint list");
    op->run();
}

/**
 * @brief Initiate an asynchronous opportunistic-TLS (STARTTLS) connection.
 *
 * Connects the TCP layer in cleartext, runs @p Negotiator_ 's plaintext negotiation
 * (it owns the wire format — PostgreSQL SSLRequest, SMTP/IMAP `STARTTLS`, …), and,
 * if the peer agrees, completes a TLS client handshake — all asynchronously on the
 * event loop, reusing the same watcher/deadline/lifetime machinery as `connect()`.
 * The callback receives a ready @p Socket_ (secure when the upgrade happened) or an
 * socket never open on failure, exactly like `connect()`. A negotiator that throws
 * fails the connect (since 3.4, Huly QB-1353).
 *
 * @tparam Socket_ The (secure) socket type to deliver, e.g. `qb::io::tcp::ssl::socket`.
 * @tparam Negotiator_ A @ref StarttlsNegotiator policy.
 * @tparam Func_ Callback type, invoked once with `Socket_&&`.
 */
template <typename Socket_, typename Negotiator_, typename Func_>
requires StarttlsNegotiator<Negotiator_> && completion_candidate<Func_>
void
starttls_connect(uri const &remote, Func_ &&func, qb::duration timeout = qb::duration::zero(), bool verify_peer = true) {
    auto op = std::make_shared<connector<Socket_, Func_, Negotiator_>>(std::forward<Func_>(func), remote, qb::detail::to_ev_seconds(timeout),
                                                                       verify_peer);
    QB_LOG_DEBUG("Connector: Initializing STARTTLS for " << remote.source());
    op->run();
}

/**
 * @brief STARTTLS connect with a caller-supplied socket carrying its own TLS policy.
 * @details Mirrors `connect(existing, remote, func, ...)` for the opportunistic-TLS path: pass a secure
 *          socket already built from a `qb::io::ssl::Context` (custom CA via `trust()`, client certificate
 *          via `identity()`, verify mode, ALPN, …). There is no `verify_peer` bool — the socket's Context
 *          governs verification, so the connector never forces `set_insecure()`. This is the escape from the
 *          bool-only limitation of the other overload: custom-CA / client-cert / mTLS over STARTTLS
 *          (PostgreSQL `SSLRequest`, SMTP/IMAP `STARTTLS`, …). A broken Context fails the connect: `ssl::error::setup_failed`.
 * @tparam Socket_ The (secure) socket type to deliver, e.g. `qb::io::tcp::ssl::socket`.
 * @tparam Negotiator_ A @ref StarttlsNegotiator policy.
 */
template <typename Socket_, typename Negotiator_, typename Func_>
requires StarttlsNegotiator<Negotiator_> && completion_candidate<Func_>
void
starttls_connect(Socket_ &&existing, uri const &remote, Func_ &&func, qb::duration timeout = qb::duration::zero()) {
    auto op = std::make_shared<connector<Socket_, Func_, Negotiator_>>(std::forward<Func_>(func), std::move(existing), remote,
                                                                       qb::detail::to_ev_seconds(timeout), /*verify_peer*/ true);
    QB_LOG_DEBUG("Connector: Initializing STARTTLS (Context socket) for " << remote.source());
    op->run();
}

// =============================================================================
// C++20 Coroutine Support
// =============================================================================

#ifdef __cpp_impl_coroutine
// Coroutines are available (C++20/23).
// <coroutine>, <optional> and <chrono> are included at the top of this file, outside
// `namespace qb::io::async::tcp` -- see the note there.

/**
 * @defgroup CoroutineTCP Coroutine TCP Connectors
 * @brief C++20 coroutine awaiters for TCP connections
 *
 * These classes enable `co_await` style programming for TCP connections,
 * wrapping the callback-based connector with a modern coroutine interface.
 *
 * @code
 * auto socket = co_await qb::io::async::tcp::connect(
 *     uri{"tcp://localhost:6379"}, 5s
 * );
 * if (socket) { // use socket
 *     // ...
 * }
 * @endcode
 */

} // namespace qb::io::async::tcp

// What the awaiters below keep, in `qb::io::async::detail` (a namespace of 3.3.0's headers): a `detail` declared
// under `qb::io::async::tcp` made the name ambiguous to a program that imports that namespace and has its own.
namespace qb::io::async::detail {

/**
 * @brief What an awaited connect that failed tells its awaiter: the
 *        connect's failure, not TLS's alone. After a suspension the thread's last error is no one's to rely on -- other
 *        work ran --: the awaiter keeps it.
 */
struct connect_failure {
    std::error_code error;   ///< Empty: it connected, or was not awaited yet.
    std::string     message; ///< OpenSSL's reason for `error`, or the resolver's sentence; empty when none.

    /// Read in the completion: the connect's own error, typed (`connector::failure_code()`, the code a two-argument
    /// completion is handed), and its reason -- OpenSSL's, read from the never-open socket for a TLS failure it recorded;
    /// the resolver's sentence for a code of the resolver's category (POSIX; Windows' are system codes) --, else none.
    template <typename Socket_>
    void
    take(Socket_ const &socket, std::error_code const &code) noexcept {
        error = code;
        try {
            if constexpr (qb::io::async::detail::keeps_tls_record<Socket_>) {
                auto const &record = qb::io::async::detail::tls_record(socket);
                if (std::error_code const failure = record.tls_failure(); failure && failure == code) {
                    message = record.tls_failure_message();
                    return;
                }
            }
            if (&code.category() == &qb::io::resolver_category())
                message = code.message();
        } catch (...) {
            // the reason could not be kept: the error alone
        }
    }
};

/**
 * @brief A connect awaiter's result, handed back once: the first `await_resume()` takes it and
 *        leaves the optional disengaged. Awaited again, the awaiter resumes at once with an EMPTY optional -- a socket is
 *        never handed back that is not connected -- and its `error()` answers the first await's failure if it failed,
 *        else `std::errc::invalid_argument`: a result taken once, as `pthread_join()` on a thread already joined answers.
 */
template <typename Socket_>
[[nodiscard]] std::optional<Socket_>
take_once(std::optional<Socket_> &result, connect_failure &failure, bool &taken) noexcept(std::is_nothrow_move_constructible_v<Socket_>) {
    if (std::exchange(taken, true) && !failure.error)
        failure.error = std::make_error_code(std::errc::invalid_argument);
    std::optional<Socket_> out = std::move(result);
    result.reset();
    return out;
}

} // namespace qb::io::async::detail

namespace qb::io::async::tcp {

/**
 * @brief Coroutine awaiter for TCP connection establishment
 * @ingroup CoroutineTCP
 * @tparam Socket_ The socket type
 *
 * This awaiter wraps the callback-based tcp::connect with a C++20 coroutine
 * interface. It suspends the coroutine until connection completes and resumes
 * with std::optional<Socket_>: empty on every failure, whose cause `error()` and `message()` tell.
 */
template <typename Socket_>
class connect_awaiter {
    static constexpr char const *qb_suspension_kind = "connect"; ///< suspension tracking (coroutine/tracking.h)

    struct state_t {
        std::optional<Socket_>  result;
        detail::connect_failure failure; ///< `error()`, `message()`: the connect's failure, when it failed
        std::coroutine_handle<> handle{};
        // (no scheduler cached for the resume: Huly QB-1234)
        bool ready{false};
        bool active{true};
        bool taken{false}; ///< the result was handed back once: awaited again, nothing is
    };

    uri                           _remote;
    std::vector<qb::io::endpoint> _endpoints; ///< the endpoint-list form (since 3.3): tried in order
    std::string                   _host;      ///< its TLS name
    bool                          _listed{false};
    qb::duration                  _timeout;
    bool                          _verify_peer{true};
    std::shared_ptr<state_t>      _state{std::make_shared<state_t>()};

    ::qb::io::async::detail::foreign_wait _foreign{};

public:
    explicit connect_awaiter(uri remote, qb::duration timeout = qb::duration::zero(), bool verify_peer = true)
        : _remote(std::move(remote))
        , _timeout(timeout)
        , _verify_peer(verify_peer) {}

    /// The endpoint-list form (since 3.3): the first of `endpoints` that answers, `host` for TLS.
    connect_awaiter(std::vector<qb::io::endpoint> endpoints, std::string host, qb::duration timeout = qb::duration::zero(),
                    bool verify_peer = true)
        : _endpoints(std::move(endpoints))
        , _host(std::move(host))
        , _listed(true)
        , _timeout(timeout)
        , _verify_peer(verify_peer) {}

    // Neither copyable nor movable (Huly QB-302): the destructor deactivates the shared state, so a copy -- and
    // a "move", which was one (the user-declared destructor suppresses the implicit move) -- destroyed first left
    // the live awaiter's connect unable to resume it. The factories return a prvalue (guaranteed copy elision), so
    // neither is needed: the rule of timeout_awaiter and awaiter_base.
    connect_awaiter(const connect_awaiter &)            = delete;
    connect_awaiter(connect_awaiter &&)                 = delete;
    connect_awaiter &operator=(const connect_awaiter &) = delete;
    connect_awaiter &operator=(connect_awaiter &&)      = delete;

    [[nodiscard]] bool
    await_ready() const noexcept {
        return _state->ready;
    }

    template <typename Promise>
    bool
    await_suspend(std::coroutine_handle<Promise> h) {
        ::qb::io::async::detail::track_suspension(h.address(), qb_suspension_kind);
        _foreign.prepare(h);
        _state->handle = h;
        // The thread's scheduler is bound here if none is, as it always was; none is kept for the resume,
        // which goes through the one current at the completion (Huly QB-1234).
        (void) ::qb::io::async::CoroutineScheduler::current();

        auto state      = _state;
        auto on_connect = [state](Socket_ &&socket, std::error_code const &error) { // the connect's own, typed
            if (!state->active)
                return;
            if (socket.is_open()) {
                state->result = std::move(socket);
            } else {
                state->failure.take(socket, error);
            }
            state->ready = true;
            // Resume through the scheduler current NOW, binding the loop's if none is (Huly QB-1234). The
            // awaiter cached the one current at its suspension and resumed through it when none was current
            // here; but a connect driven by hand -- never spawned -- can be kept across
            // `listener::reset_coro_scheduler()`, which destroys that scheduler, and the connect's event
            // survives the reset: the resume wrote into the freed scheduler. See the long note on
            // `awaiter_base::on_event_ready` (qb/io/async/coroutine/awaiter.h): this callback runs on the
            // loop thread, so the current scheduler is the pumped one.
            // A completion after the awaiter resumed or went is dropped above (`active` false, `handle` null).
            if (state->handle)
                ::qb::io::async::schedule_via_current(state->handle);
        };
        if (_listed)
            ::qb::io::async::tcp::connect<Socket_>(std::move(_endpoints), std::move(_host), std::move(on_connect), _timeout, _verify_peer);
        else
            ::qb::io::async::tcp::connect<Socket_>(_remote, std::move(on_connect), _timeout, _verify_peer);
        return true;
    }

    [[nodiscard]] std::optional<Socket_>
    await_resume() {
        _foreign.resumed();
        _state->active = false;
        _state->handle = {};
        return detail::take_once(_state->result, _state->failure, _state->taken);
    }

    ~connect_awaiter() {
        _state->active = false;
        _state->handle = {};
    }

    /**
     * @brief The connect's failure, once the `co_await` resumed with an empty optional -- which it does on every failure,
     *        as documented: a socket is never handed back that is not connected.
     * @return For a TLS handshake that failed, what the socket recorded (`tls_failure()`); for a name with no address,
     *         the resolver's answer (`qb::io::resolver_category()`, or a system code); else the system's error of the
     *         attempt that ended the run (a refusal, ETIMEDOUT, ECONNRESET). Empty when it connected, or before it was
     *         awaited; awaited again after it connected, `std::errc::invalid_argument` (`detail::take_once()`). Read on a
     *         named awaiter: `auto op = connect<transport::stcp>(remote, 5s); auto socket = co_await op; if (!socket)
     *         log(op.error().message());`.
     */
    [[nodiscard]] std::error_code
    error() const noexcept {
        return _state->failure.error;
    }

    /// OpenSSL's reason for `error()` ("certificate verify failed: ..."), or the resolver's sentence where its code has the
    /// resolver's own category (POSIX); empty for a system code -- every resolver answer on Windows: `error().message()` reads one everywhere.
    [[nodiscard]] std::string const &
    message() const noexcept {
        return _state->failure.message;
    }
};

/**
 * @brief Factory function for TCP connection awaiter
 * @ingroup CoroutineTCP
 * @tparam Transport The transport type (default: transport::tcp)
 * @param remote The remote endpoint URI
 * @param timeout Connection timeout (default: 0ms = no timeout)
 * @return connect_awaiter with appropriate socket type
 */
template <typename Transport = qb::io::transport::tcp>
[[nodiscard]] auto
connect(uri remote, qb::duration timeout = qb::duration::zero(), bool verify_peer = true) {
    using socket_type = typename Transport::transport_io_type;
    return connect_awaiter<socket_type>{std::move(remote), timeout, verify_peer};
}

/**
 * @brief Factory for the endpoint-list connect awaiter (since 3.3): the first of `endpoints` that answers
 * @ingroup CoroutineTCP
 * @tparam Transport The transport type (default: transport::tcp)
 * @param endpoints Addresses to try, in order (see the callback form for the fallback rules)
 * @param host Name for TLS -- SNI and certificate verification; ignored by a plain socket
 * @param timeout The whole connect's deadline (default: none)
 * @code
 * auto eps  = co_await qb::io::async::offload([](std::string h) {   // resolve off the loop
 *     std::vector<qb::io::endpoint> out;
 *     qb::io::socket::resolve_v4(out, h.c_str(), 6379);
 *     return out;
 * }, std::string{"cache.internal"});
 * auto sock = co_await qb::io::async::tcp::connect(std::move(eps), "cache.internal", std::chrono::seconds{5});
 * @endcode
 */
template <typename Transport = qb::io::transport::tcp>
[[nodiscard]] auto
connect(std::vector<qb::io::endpoint> endpoints, std::string host, qb::duration timeout = qb::duration::zero(), bool verify_peer = true) {
    using socket_type = typename Transport::transport_io_type;
    return connect_awaiter<socket_type>{std::move(endpoints), std::move(host), timeout, verify_peer};
}

/**
 * @brief Awaiter for connecting with existing socket
 * @ingroup CoroutineTCP
 * @tparam Socket_ The socket type
 */
template <typename Socket_>
class connect_with_socket_awaiter {
    static constexpr char const *qb_suspension_kind = "connect"; ///< suspension tracking (coroutine/tracking.h)

    struct state_t {
        std::optional<Socket_>  result;
        detail::connect_failure failure; ///< `error()`, `message()`: the connect's failure, when it failed
        std::coroutine_handle<> handle{};
        // (no scheduler cached for the resume: Huly QB-1234)
        bool ready{false};
        bool active{true};
        bool taken{false}; ///< the result was handed back once: awaited again, nothing is
    };

    Socket_                  _socket;
    uri                      _remote;
    qb::duration             _timeout;
    bool                     _verify_peer{true};
    std::shared_ptr<state_t> _state{std::make_shared<state_t>()};

    ::qb::io::async::detail::foreign_wait _foreign{};

public:
    connect_with_socket_awaiter(Socket_ &&sock, uri remote, qb::duration timeout, bool verify_peer = true)
        : _socket(std::move(sock))
        , _remote(std::move(remote))
        , _timeout(timeout)
        , _verify_peer(verify_peer) {}

    // Neither copyable nor movable: see connect_awaiter (Huly QB-302).
    connect_with_socket_awaiter(const connect_with_socket_awaiter &)            = delete;
    connect_with_socket_awaiter(connect_with_socket_awaiter &&)                 = delete;
    connect_with_socket_awaiter &operator=(const connect_with_socket_awaiter &) = delete;
    connect_with_socket_awaiter &operator=(connect_with_socket_awaiter &&)      = delete;

    [[nodiscard]] bool
    await_ready() const noexcept {
        return _state->ready;
    }

    template <typename Promise>
    bool
    await_suspend(std::coroutine_handle<Promise> h) {
        ::qb::io::async::detail::track_suspension(h.address(), qb_suspension_kind);
        _foreign.prepare(h);
        _state->handle = h;
        // The thread's scheduler is bound here if none is, as it always was; none is kept for the resume,
        // which goes through the one current at the completion (Huly QB-1234).
        (void) ::qb::io::async::CoroutineScheduler::current();

        auto state = _state;
        ::qb::io::async::tcp::connect<Socket_>(
            std::move(_socket), _remote,
            [state](Socket_ &&socket, std::error_code const &error) { // the connect's own, typed
                if (!state->active)
                    return;
                if (socket.is_open()) {
                    state->result = std::move(socket);
                } else {
                    state->failure.take(socket, error);
                }
                state->ready = true;
                // Resume through the scheduler current NOW, binding the loop's if none is (Huly QB-1234). The
                // awaiter cached the one current at its suspension and resumed through it when none was current
                // here; but a connect driven by hand -- never spawned -- can be kept across
                // `listener::reset_coro_scheduler()`, which destroys that scheduler, and the connect's event
                // survives the reset: the resume wrote into the freed scheduler. See the long note on
                // `awaiter_base::on_event_ready` (qb/io/async/coroutine/awaiter.h): this callback runs on the
                // loop thread, so the current scheduler is the pumped one.
                // A completion after the awaiter resumed or went is dropped above (`active` false, `handle` null).
                if (state->handle)
                    ::qb::io::async::schedule_via_current(state->handle);
            },
            _timeout, _verify_peer);
        return true;
    }

    [[nodiscard]] std::optional<Socket_>
    await_resume() {
        _foreign.resumed();
        _state->active = false;
        _state->handle = {};
        return detail::take_once(_state->result, _state->failure, _state->taken);
    }

    ~connect_with_socket_awaiter() {
        _state->active = false;
        _state->handle = {};
    }

    /**
     * @brief The connect's failure, once the `co_await` resumed with an empty optional -- which it does on every failure,
     *        as documented: a socket is never handed back that is not connected.
     * @return For a TLS handshake that failed, what the socket recorded (`tls_failure()`); for a name with no address,
     *         the resolver's answer (`qb::io::resolver_category()`, or a system code); else the system's error of the
     *         attempt that ended the run (a refusal, ETIMEDOUT, ECONNRESET). Empty when it connected, or before it was
     *         awaited; awaited again after it connected, `std::errc::invalid_argument` (`detail::take_once()`). Read on a
     *         named awaiter: `auto op = connect<transport::stcp>(remote, 5s); auto socket = co_await op; if (!socket)
     *         log(op.error().message());`.
     */
    [[nodiscard]] std::error_code
    error() const noexcept {
        return _state->failure.error;
    }

    /// OpenSSL's reason for `error()` ("certificate verify failed: ..."), or the resolver's sentence where its code has the
    /// resolver's own category (POSIX); empty for a system code -- every resolver answer on Windows: `error().message()` reads one everywhere.
    [[nodiscard]] std::string const &
    message() const noexcept {
        return _state->failure.message;
    }
};

/**
 * @brief Factory function for connecting with existing socket
 * @ingroup CoroutineTCP
 * @tparam Transport The transport type (default: transport::tcp)
 * @param existing_socket Socket to use for the connection (will be moved)
 * @param remote The remote endpoint URI
 * @param timeout Connection timeout (default: 0ms = no timeout)
 * @param verify_peer For secure transports, whether to verify the server certificate chain and name (default). Since 3.4.
 */
template <typename Transport = qb::io::transport::tcp>
[[nodiscard]] auto
connect_with_socket(typename Transport::transport_io_type &&existing_socket, uri remote, qb::duration timeout = qb::duration::zero(),
                    bool verify_peer = true) {
    using socket_type = typename Transport::transport_io_type;
    return connect_with_socket_awaiter<socket_type>{std::move(existing_socket), std::move(remote), timeout, verify_peer};
}

/**
 * @brief Coroutine awaiter for an opportunistic-TLS (STARTTLS) connection.
 * @ingroup CoroutineTCP
 *
 * The `co_await` counterpart of `starttls_connect()`: suspends until the cleartext
 * connect + negotiation + (optional) TLS handshake complete, then resumes with
 * `std::optional<Socket_>` (empty on failure; `error()` and `message()` tell why). Same machinery as @ref connect_awaiter.
 */
template <typename Socket_, typename Negotiator_>
class starttls_connect_awaiter {
    static constexpr char const *qb_suspension_kind = "connect"; ///< suspension tracking (coroutine/tracking.h)

    struct state_t {
        std::optional<Socket_>  result;
        detail::connect_failure failure; ///< `error()`, `message()`: the connect's failure, when it failed
        std::coroutine_handle<> handle{};
        // (no scheduler cached for the resume: Huly QB-1234)
        bool ready{false};
        bool active{true};
        bool taken{false}; ///< the result was handed back once: awaited again, nothing is
    };

    uri                      _remote;
    qb::duration             _timeout;
    bool                     _verify_peer{true};
    std::shared_ptr<state_t> _state{std::make_shared<state_t>()};

    ::qb::io::async::detail::foreign_wait _foreign{};

public:
    explicit starttls_connect_awaiter(uri remote, qb::duration timeout = qb::duration::zero(), bool verify_peer = true)
        : _remote(std::move(remote))
        , _timeout(timeout)
        , _verify_peer(verify_peer) {}

    // Neither copyable nor movable: see connect_awaiter (Huly QB-302).
    starttls_connect_awaiter(const starttls_connect_awaiter &)            = delete;
    starttls_connect_awaiter(starttls_connect_awaiter &&)                 = delete;
    starttls_connect_awaiter &operator=(const starttls_connect_awaiter &) = delete;
    starttls_connect_awaiter &operator=(starttls_connect_awaiter &&)      = delete;

    [[nodiscard]] bool
    await_ready() const noexcept {
        return _state->ready;
    }

    template <typename Promise>
    bool
    await_suspend(std::coroutine_handle<Promise> h) {
        ::qb::io::async::detail::track_suspension(h.address(), qb_suspension_kind);
        _foreign.prepare(h);
        _state->handle = h;
        // The thread's scheduler is bound here if none is, as it always was; none is kept for the resume,
        // which goes through the one current at the completion (Huly QB-1234).
        (void) ::qb::io::async::CoroutineScheduler::current();

        auto state = _state;
        ::qb::io::async::tcp::starttls_connect<Socket_, Negotiator_>(
            _remote,
            [state](Socket_ &&socket, std::error_code const &error) { // the connect's own, typed
                if (!state->active)
                    return;
                if (socket.is_open())
                    state->result = std::move(socket);
                else
                    state->failure.take(socket, error);
                state->ready = true;
                // Resume through the scheduler current NOW, binding the loop's if none is (Huly QB-1234). The
                // awaiter cached the one current at its suspension and resumed through it when none was current
                // here; but a connect driven by hand -- never spawned -- can be kept across
                // `listener::reset_coro_scheduler()`, which destroys that scheduler, and the connect's event
                // survives the reset: the resume wrote into the freed scheduler. See the long note on
                // `awaiter_base::on_event_ready` (qb/io/async/coroutine/awaiter.h): this callback runs on the
                // loop thread, so the current scheduler is the pumped one.
                // A completion after the awaiter resumed or went is dropped above (`active` false, `handle` null).
                if (state->handle)
                    ::qb::io::async::schedule_via_current(state->handle);
            },
            _timeout, _verify_peer);
        return true;
    }

    [[nodiscard]] std::optional<Socket_>
    await_resume() {
        _foreign.resumed();
        _state->active = false;
        _state->handle = {};
        return detail::take_once(_state->result, _state->failure, _state->taken);
    }

    ~starttls_connect_awaiter() {
        _state->active = false;
        _state->handle = {};
    }

    /**
     * @brief The connect's failure, once the `co_await` resumed with an empty optional -- which it does on every failure,
     *        as documented: a socket is never handed back that is not connected.
     * @return For a TLS handshake that failed, what the socket recorded (`tls_failure()`); for a name with no address,
     *         the resolver's answer (`qb::io::resolver_category()`, or a system code); else the system's error of the
     *         attempt that ended the run (a refusal, ETIMEDOUT, ECONNRESET). Empty when it connected, or before it was
     *         awaited; awaited again after it connected, `std::errc::invalid_argument` (`detail::take_once()`). Read on a
     *         named awaiter: `auto op = connect<transport::stcp>(remote, 5s); auto socket = co_await op; if (!socket)
     *         log(op.error().message());`.
     */
    [[nodiscard]] std::error_code
    error() const noexcept {
        return _state->failure.error;
    }

    /// OpenSSL's reason for `error()` ("certificate verify failed: ..."), or the resolver's sentence where its code has the
    /// resolver's own category (POSIX); empty for a system code -- every resolver answer on Windows: `error().message()` reads one everywhere.
    [[nodiscard]] std::string const &
    message() const noexcept {
        return _state->failure.message;
    }
};

/**
 * @brief Factory for the STARTTLS connection awaiter (parity with `connect()`).
 * @ingroup CoroutineTCP
 * @tparam Transport The secure transport, e.g. `qb::io::transport::stcp`.
 * @tparam Negotiator_ A @ref StarttlsNegotiator policy.
 *
 * Pass all three arguments explicitly (`uri, timeout, verify_peer`) — both template
 * parameters are required, so a 2-argument call would be ambiguous with the callback
 * overload.
 */
template <typename Transport, typename Negotiator_>
requires StarttlsNegotiator<Negotiator_>
[[nodiscard]] auto
starttls_connect(uri remote, qb::duration timeout, bool verify_peer = true) {
    using socket_type = typename Transport::transport_io_type;
    return starttls_connect_awaiter<socket_type, Negotiator_>{std::move(remote), timeout, verify_peer};
}

#endif // __cpp_impl_coroutine

} // namespace qb::io::async::tcp

#endif // QB_IO_ASYNC_TCP_CONNECTOR_H
