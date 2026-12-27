/**
 * @file qb/io/async/teardown.h
 * @brief Run an io object's teardown hooks -- `on(event::disconnected&&)`, `on(event::dispose&&)` --
 *        with what they throw contained, so the teardown around them always completes.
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
 * @ingroup Async
 */

#ifndef QB_IO_ASYNC_TEARDOWN_H
#define QB_IO_ASYNC_TEARDOWN_H

#include <concepts>
#include <exception>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>
#include <qb/io.h>                          /* QB_LOG_WARN */
#include <qb/io/async/event/disconnected.h> /* event::disconnect_reason */
#include <qb/io/async/lingering_close.h>    /* detail::close_after_peer, detail::default_linger */
#include <qb/io/stream.h>                   /* qb::detail::end_and_close */
#include <qb/io/system/sys__socket.h>       /* qb::io::invalid_socket, QB_SD_SEND, ::shutdown */
#include <qb/io/tcp/ssl/error.h>            /* qb::io::ssl::failure_marker: no OpenSSL */
#include <qb/system/time.h>                 /* qb::duration */
#include <qb/utility/branch_hints.h>        /* QB_NOINLINE, QB_COLD */
#include <qb/utility/part.h>                /* qb::detail::found_part, the io bases declared */
#include <qb/utility/type_traits.h>         /* qb::has_disconnect */

namespace qb::io::async::detail {

/**
 * @brief Run one teardown hook of an io object, containing what it throws.
 * @details Every `dispose()` -- `input<>`, `output<>`, `io<>`, `buffered_io<>` -- runs the derived
 *          class's `on(event::disconnected&&)` and then steps nothing may skip: it stops a standalone
 *          object's watcher, or hands a session back to its server, and fires `on(event::dispose&&)`.
 *          A hook that threw skipped them all. The listener contains the exception, so nothing crashed,
 *          and the object was left half torn down: its watcher still armed on a disposed io, which a
 *          readable fd (a client waiting in an acceptor's backlog, an EOF) then dispatched on every
 *          pass while `dispose()` returned at once -- a loop spinning on nothing -- or a session never
 *          handed back to its server (Huly QB-256). The exception is contained here, logged with its
 *          text, and the teardown goes on. `noexcept` is also what makes a `dispose()` reached from
 *          `disconnect_now()`, itself `noexcept`, safe from a throwing hook.
 *
 *          Out of line and cold: a teardown runs once per connection, and the hook's code, inlined into
 *          this frame, stays out of the io dispatch that reaches it.
 * @param hook The hook's name, for the log line.
 * @param run  A lambda written inside the base's member function that calls the hook: a lambda keeps
 *             the access of the function it is written in, so a handler its class declares private and
 *             exposes to the base still binds.
 */
template <typename Run>
QB_NOINLINE QB_COLD void
run_teardown_hook([[maybe_unused]] char const *hook, Run &&run) noexcept {
    try {
        std::forward<Run>(run)();
    } catch ([[maybe_unused]] std::exception const &e) {
        QB_LOG_WARN("[qb-io] " << hook << " threw: " << e.what() << " -- contained, the teardown completes");
    } catch (...) {
        QB_LOG_WARN("[qb-io] " << hook << " threw a non-std exception -- contained, the teardown completes");
    }
}

/**
 * @brief Log the exception a handler threw, from inside the `catch (...)` that contains it: rethrown here to read its
 *        `what()`, one WARN line naming the handler and what follows (Huly QB-1283).
 * @details Out of line and cold, so that the frame that contains the exception -- an io's read loop, its write pass --
 *          keeps one `catch (...)` and a call. Called anywhere else, with no exception being handled, it would
 *          terminate: only from a `catch` block.
 * @param handler The handler's name, for the log line.
 * @param outcome What the caller does next, for the log line.
 */
QB_NOINLINE QB_COLD inline void
log_handler_exception([[maybe_unused]] char const *handler, [[maybe_unused]] char const *outcome) noexcept {
    try {
        throw;
    } catch ([[maybe_unused]] std::exception const &e) {
        QB_LOG_WARN("[qb-io] " << handler << " threw: " << e.what() << " -- contained, " << outcome);
    } catch (...) {
        QB_LOG_WARN("[qb-io] " << handler << " threw a non-std exception -- contained, " << outcome);
    }
}

/// Whether an io base has ended: disposed of, or given the reason its next dispatch disposes of it with. One of qb's says
/// so by its state, never by its reason alone: the clean end its peer made leaves that 0 (`peer_closed`), as before any
/// end. A component of the program's own (`base_io_t`) says so by its reason where it has one, and by nothing else: an
/// `is_connected()` of its own may mean another thing.
template <typename Io>
[[nodiscard]] bool
has_ended(Io const &io) noexcept {
    if constexpr (!std::is_void_v<qb::detail::found_part<Io, input, output, qb::io::async::io, buffered_io>>)
        return !io.is_connected();
    else if constexpr (requires { io.disconnection_reason(); })
        return io.disconnection_reason() != 0;
    else
        return false;
}

/**
 * @brief End an io object whose handler threw (Huly QB-1283): the exception logged, the object disconnected with
 *        `disconnect_reason::handler_error`. Called from the `catch (...)` that contains it.
 * @details The handler stopped part-way: what it left of the object's state -- and of its protocol's, a switch
 *          included -- is unknown, and a peer that can make it throw would make it throw on every message. So the
 *          connection ends, as asyncio, Twisted and Go's net/http end one whose data handler raised or panicked, and as
 *          qb-io ends one on a protocol error -- exactly as if the handler had called `disconnect(handler_error)` where
 *          it threw: no further message is dispatched and nothing more is published; the frame that called the handler
 *          finishes its own steps (a read loop ends its pass, a write pass may send part of the output queued -- what
 *          the socket takes then -- and the rest is dropped; a notification that frame owes may still be called); the
 *          next dispatch disposes of the object, and `on(event::disconnected&&)` reads the reason.
 * @param io      The io base (`input<>`, `output<>`, `io<>`, `buffered_io<>`), whose `disconnect(int)` is called --
 *                never one the derived class declares.
 * @param handler The handler's name, for the log line.
 * @param reason_before The reason the object had when the handler was called: 0 everywhere but a QUIC stream session
 *                told `on(event::eos)` after its protocol ended it (protocol_error, set by qb-io). Not the handler's
 *                own.
 */
template <typename Io>
QB_NOINLINE QB_COLD void
end_on_handler_exception(Io &io, char const *handler, int reason_before = 0) noexcept {
    // An object that had ended before its handler threw -- the handler ended it itself, with a reason of its own --:
    // that end, and its reason, stand, as a datagram object's does. Overwritten, on(event::disconnected)
    // read handler_error for an end the handler had chosen. The reason the object had when qb-io called the handler is
    // not the handler's: the throw ends it with handler_error. Reasons are compared, not who set them: a
    // handler that sets the very reason qb-io had set (protocol_error, on a QUIC stream session's on(eos)) and then
    // throws cannot be told apart, and ends with handler_error too.
    // So does the end its peer had made, whose reason is 0: a client kept after its connection, its timer still running.
    bool ended = detail::has_ended(io);
    if constexpr (requires { io.disconnection_reason(); })
        ended = ended && (reason_before == 0 || io.disconnection_reason() != reason_before);
    if (ended) {
        log_handler_exception(handler, "the object ends: it had ended before its handler threw");
        return;
    }
    log_handler_exception(handler, "the object ends (handler_error)");
    io.disconnect(static_cast<int>(event::disconnect_reason::handler_error));
}

/**
 * @brief What a handler's exception does to its io object (Huly QB-1283).
 */
enum class after_throw : bool {
    ends,    ///< A connection: it ends with `handler_error` (`end_on_handler_exception()`).
    goes_on, ///< An object that serves every peer through ONE socket -- a datagram object, an acceptor: logged, it goes on.
};

/**
 * @brief What `run_session_handler()` reads, before the handler, of the io base `Io` it is given: for the `io<>` of an
 *        object derived from `destructible_in_handlers` -- `qb/io/async/destructible.h` specializes this --, the mark of
 *        its frame, which says in the `catch` whether the object is still there to be ended; nothing for any other.
 */
template <typename Io>
struct handler_mark_of {
    static constexpr bool marked = false;
};

/// The line of a handler that destroyed its object, then threw (`destructible_in_handlers`): called from the `catch (...)`
/// that contains the exception. Out of line, its text here alone: no frame around a handler forms this text's address.
QB_NOINLINE QB_COLD inline void
log_handler_destroyed_its_object(char const *handler) noexcept {
    log_handler_exception(handler, "its object was destroyed by it: nothing of the object is read");
}

/**
 * @brief Run a teardown hook of an object its handlers may destroy (`destructible_in_handlers`).
 * @details The mark belongs to the caller's frame. It can still be read when the object is gone. A hook that
 *          destroys its object and throws is logged as such. Otherwise the teardown continues after the log,
 *          just as for the two-argument overload. The caller checks the same mark before touching the object again.
 *
 *          Keep the marked hook and its exception handling in one cold call. Wrapping one hook in the other
 *          changed how g++ inlined the read loop of unrelated clients in the same translation unit.
 */
template <typename Mark, typename Run>
QB_NOINLINE QB_COLD void
run_teardown_hook(char const *hook, Mark const &mark, Run &&run) noexcept {
    try {
        std::forward<Run>(run)();
    } catch (...) {
        if (mark.destroyed())
            log_handler_destroyed_its_object(hook);
        else
            log_handler_exception(hook, "the teardown completes");
    }
}

/**
 * @brief Call one of an io object's notification handlers -- `on(pending_read)`, `on(eof)`, `on(pending_write)`,
 *        `on(eos)`, a session's `on(event::timer&)` -- from inside the io's own frame, what it throws contained there
 *        (Huly QB-1283).
 * @details Contained here, not at the listener: the frame that calls the handler has steps of its own after it -- the
 *          input a TLS transport holds fed again, the output drained, the watcher re-armed -- which an exception
 *          unwinding to the listener would skip, and some of these frames are `noexcept`, where it terminated the
 *          process. On a throw a connection ends (`end_on_handler_exception()`); an object that serves every peer -- a
 *          datagram object, an acceptor -- which one handler must not take from all the others, goes on
 *          (`after_throw::goes_on`). An object whose handler destroyed it, then threw -- one derived from
 *          `destructible_in_handlers`, a connection or not -- is not read: the exception is logged as that, and the
 *          frame that called the handler reads its mark next.
 * @tparam Then   What the throw does to the object.
 * @param io      The io base, as for `end_on_handler_exception()`.
 * @param handler The handler's name, for the log line.
 * @param run     A lambda written inside the base's member function that calls the handler (it keeps that function's
 *                access, as `run_teardown_hook()`'s does).
 * @return False when the handler threw and the object is being ended -- or was destroyed by it --, true otherwise.
 */
template <after_throw Then = after_throw::ends, typename Io, typename Run>
bool
run_session_handler([[maybe_unused]] Io &io, char const *handler, Run &&run) noexcept {
    if constexpr (handler_mark_of<Io>::marked) {
        // An object its handlers may destroy (`destructible_in_handlers`): its frame's mark, read before the handler. A
        // handler that destroyed it, then threw, leaves nothing to end and nothing that goes on: the log says that.
        const typename handler_mark_of<Io>::type mark{io};
        try {
            std::forward<Run>(run)();
            return true;
        } catch (...) {
            if (mark.destroyed()) [[unlikely]] {
                log_handler_destroyed_its_object(handler);
                return false;
            }
            if constexpr (Then == after_throw::goes_on) {
                log_handler_exception(handler, "the object goes on: it serves every peer");
                return true;
            } else {
                detail::end_on_handler_exception(io, handler);
                return false;
            }
        }
    } else {
        try {
            std::forward<Run>(run)();
            return true;
        } catch (...) {
            if constexpr (Then == after_throw::goes_on) {
                log_handler_exception(handler, "the object goes on: it serves every peer");
                return true;
            } else {
                detail::end_on_handler_exception(io, handler);
                return false;
            }
        }
    }
}

/// The bound that says "this transport is not closed after its peer": a datagram transport, kept as it is. Only
/// `close_bound()` makes it: an object's own linger is never read as it, however negative.
inline constexpr qb::duration keep_descriptor{-1};

/**
 * @brief The bound of the close of a connection its own side ended (`end_transport`'s `linger`).
 * @param datagram Whether the transport is a datagram one (`detail::resets_input_per_read`): there is no stream to
 *                 end, the descriptor is kept as it is -- neither shut down nor handed to the loop (Huly QB-1284).
 * @param reason   The reason the io object ended the connection with. One of the io's own size guards --
 *                 `message_too_large`, `buffer_overflow` -- closes at once: nothing was said that a reset could
 *                 destroy, the peer is the one that sent too much or reads too little, and reading it for the bound
 *                 would serve the flood the guard just refused.
 * @param linger   The object's own bound (`io<>::linger()`), `default_linger` for one that has none (`input<>`,
 *                 `output<>`). Zero or less is "at once", as `set_linger()` documents: a negative one is never read
 *                 as `keep_descriptor`, which would keep the half-closed descriptor in the object.
 * @return `keep_descriptor`, zero ("close at once") or `linger`, positive.
 */
[[nodiscard]] constexpr qb::duration
close_bound(bool datagram, int reason, qb::duration linger) noexcept {
    if (datagram)
        return keep_descriptor;
    if (reason == static_cast<int>(event::disconnect_reason::message_too_large)
        || reason == static_cast<int>(event::disconnect_reason::buffer_overflow))
        return qb::duration::zero();
    return linger > qb::duration::zero() ? linger : qb::duration::zero();
}

/**
 * @brief A transport that carries a TLS session this side can end: `tcp::ssl::socket`, the transport of every TLS
 *        stream.
 * @details TLS has its own end of stream -- the `close_notify` alert -- and a peer that reads the TCP FIN without it
 *          cannot tell a stream its sender ended from one something cut (OpenSSL 3 reports an unexpected EOF). The
 *          transport sends it (`close_notify()`: once, never awaited, never blocking) or ends its session without
 *          a word (`quiet_shutdown()`); WHICH is decided here, where the io object knows whether it wrote
 *          everything it had queued, whoever ended the connection (`end_cut_stream`, `end_transport`; Huly QB-1270).
 */
template <typename Transport>
concept tls_transport = qb::detail::on_tls_socket<Transport>;

/**
 * @brief Whether this side ended the connection by a TLS alert: a handshake it refused, a TLS error it found after it (Huly
 *        QB-1414, QB-1426).
 * @details The call that failed is the transport's own, as for a reset or the peer's end, but it is this side that ended the
 *          connection, and the peer has the alert to read: it is closed after its peer, as one its object ended. False on
 *          any other transport.
 */
struct ended_by_alert_fn {
    template <typename Transport>
    [[nodiscard]] constexpr bool
    operator()([[maybe_unused]] Transport &transport) const noexcept {
        if constexpr (tls_transport<Transport>)
            return qb::detail::tls_part(transport).ended_by_its_alert_();
        else
            return false;
    }
};
inline constexpr ended_by_alert_fn ended_by_alert{};

/**
 * @brief End without a word the TLS stream of a connection that does not end as a whole one; nothing on any other
 *        transport.
 * @details A connection that ends with output still queued, whoever ended it: the output is dropped, so the stream
 *          is cut short and a `close_notify` would tell the peer it is whole. Every other stream is left to say it:
 *          through `end_transport` when the descriptor goes to the loop, from `ssl::socket::disconnect()` when the
 *          transport closes with its object -- a session's destructor (a linger of zero, a size guard), a connection
 *          the peer ended, where the alert answers the peer's own --, and not a second time after a
 *          lingering `close_after_deliver()`. `io<>::dispose()` and `output<>::dispose()` judge the stream BEFORE
 *          `on(event::disconnected&&)` runs, with what is queued then -- a hook that closes the transport itself, or
 *          empties the queue, changes nothing -- and a session's once more after it, with what the hook queued; an
 *          `input<>` has no queue and is judged once. Inside the hook a stream so ended takes no more output.
 * @param complete      Whether the object wrote everything it had queued: its `pendingWrite()` is zero.
 */
template <typename Transport>
constexpr void
end_cut_stream([[maybe_unused]] Transport &transport, [[maybe_unused]] bool complete) noexcept {
    if constexpr (tls_transport<Transport>) {
        if (!complete)
            qb::detail::tls_part(transport).quiet_shutdown();
    }
}

/**
 * @brief Mark as cut the TLS stream of a transport that leaves its object with output still queued; nothing on any
 *        other transport.
 * @details `io_handler::extractSession()`: the session's queue dies with the session and the transport goes on under
 *          another owner. The octets are missing from the middle of the stream: its end must not say it is whole
 *          (`ssl::socket::mark_cut()`), and the stream must go on meanwhile -- which is why it is not ended here.
 */
template <typename Transport>
constexpr void
mark_cut_stream([[maybe_unused]] Transport &transport, [[maybe_unused]] bool output_queued) noexcept {
    if constexpr (tls_transport<Transport>) {
        if (output_queued)
            qb::detail::tls_part(transport).mark_cut();
    }
}

/**
 * @brief Shut the sending side of a connection whose output is delivered: a TLS transport tells its peer first.
 * @details The half-close of a lingering `close_after_deliver()` (Huly QB-1089): the alert follows the delivered
 *          bytes and precedes the FIN, and the session then reads its peer through TLS as before -- the peer's own
 *          `close_notify` ends the linger like its EOF. The session is in a dispatch: its socket is non-blocking.
 * @return Whether the socket took the shutdown.
 */
template <typename Transport>
[[nodiscard]] bool
shutdown_send([[maybe_unused]] Transport &transport, std::remove_cv_t<decltype(qb::io::invalid_socket)> handle) noexcept {
    if constexpr (tls_transport<Transport>)
        static_cast<void>(qb::detail::tls_part(transport).close_notify());
    return ::shutdown(handle, QB_SD_SEND) == 0;
}

/**
 * @brief End the transport of an io object's connection, once its watcher is stopped.
 * @details A standalone object -- a client, an acceptor: no server owns it -- keeps its transport for as long
 *          as it lives, and before 3.3 its `dispose()` stopped the watcher and left the transport as it was: after a
 *          `disconnect()`, a framing error or the peer's EOF the connection stayed open until the object
 *          connected again or was destroyed. The peer of a `disconnect()` never saw EOF, so a server kept the
 *          connection and the work it routed for it alive, and a client whose peer hung up stayed in CLOSE_WAIT
 *          (Huly QB-1060; qbm-http's HTTP/2 client met it as QB-1021). Every standalone `dispose()` calls this
 *          after `on(event::disconnected&&)`, which still sees the transport as the connection left it (a TLS
 *          stream that is cut is already ended there, and so is one a fatal error ended: it takes no output), and
 *          before `on(event::dispose&&)`, the one hook that may free the object; the watcher is stopped first,
 *          since libev must not watch a descriptor closed under it. How depends on who ended the connection:
 *
 *          - The peer or the socket (`ended_by_peer`): its EOF, a read or a write error. Nothing of ours can be
 *            lost -- the peer sends nothing more and what it sent was read -- so the transport is closed
 *            outright: `disconnect()` when it has one, as `stream::close()` does (the TLS socket clears its
 *            connected state there), then `close()`, which releases the descriptor. A TLS socket's
 *            `disconnect()` answers the peer's `close_notify` with this side's own when the peer ended the session
 *            with one and nothing queued is dropped (`complete`); no `close_notify` follows the peer's bare EOF or a
 *            fatal error (OpenSSL holds no session to end, and wrote the fatal alert the error called for itself),
 *            and nothing at all a reset (the socket recorded its end when it met it). One failure of the transport is
 *            this object's end, the case below: the TLS error this side found (`ended_by_alert`, Huly QB-1414,
 *            QB-1426), whose alert a close with the peer's octets unread can destroy.
 *          - This object: `disconnect()`, a framing error, a size guard, the end of `close_after_deliver()`.
 *            Closing here would reset a peer whose bytes are still unread: its next send fails, and on Windows it
 *            also drops what it received and has not read yet -- the tail of the very reply
 *            `close_after_deliver()` promised. Keeping the half-closed descriptor in the object, as 3.3 did, left
 *            a peer that kept writing blocked for ever and only postponed the reset to the object's destruction
 *            or its next connection (Huly QB-1270). So the descriptor leaves the object: a connected stream
 *            socket goes to the thread's loop, which shuts its sending side down -- the peer reads EOF once
 *            everything queued has left -- reads and drops what the peer still sends, and closes it on the peer's
 *            EOF, a socket error, `linger`, or the closer's byte budget (`detail::close_after_peer`). The
 *            transport is closed for the object from here on (`is_open()` is false, as after a peer-ended
 *            connection), which is free, destroyed or connected again at once. A `linger` of zero closes at once.
 *            A TLS transport tells its peer first, while it still owns the descriptor: one `close_notify`, when
 *            the object wrote everything it had queued (`complete`) -- whatever the bound, a `linger` of zero
 *            included: the bound is how long the peer is waited for, not whether the stream is ended properly.
 *            The alert is never waited for, and what the peer answers is dropped by the loop as bytes.
 *            A listening socket has no sending side and is not handed over: an acceptor keeps its port until its
 *            destruction. A datagram transport (`keep_descriptor`) is kept AS IT IS, whether it can give its descriptor
 *            away or not (Huly QB-1284); any other that cannot give it away is shut down for sending and kept.
 *
 *          `dispose()` of a server session calls it too, for a session that ended its own connection with nothing
 *          left to write (`io<>::dispose()`): the server releases the session at once and the loop closes the
 *          descriptor after the peer, instead of the session's destructor closing it with input unread.
 *
 *          Both are no-ops on a closed socket, so a hook that closes the transport again does nothing. A
 *          transport whose handle is not a socket is not shut down; one without `close()` is not closed.
 *          Out of line and cold, like the hooks around it.
 * @param transport     The object's transport (`Derived.transport()`).
 * @param ended_by_peer Whether the peer's EOF or a socket error ended the connection, rather than this object.
 * @param complete      Whether the object wrote everything it had queued -- its
 *                      `pendingWrite()` was zero before `on(event::disconnected&&)` ran (a hook that clears the
 *                      queue drops output all the same) and is zero after it. What a TLS transport's `close_notify`
 *                      asserts, and read by one alone: an object that disconnects with output still queued drops
 *                      it, that stream is cut, and the alert would tell the peer a truncated message is whole -- the
 *                      ambiguity the alert exists to remove, for a body the end of the connection delimits.
 * @param linger        For a connection this object ended: how long the loop waits for the peer before it closes
 *                      (`detail::close_bound`); zero closes at once, `keep_descriptor` keeps the descriptor.
 * @param nonblocking   Whether the object made the descriptor non-blocking at its start (`start()`): neither the TLS
 *                      alert nor the loop's closer sets the mode again -- two `fcntl()` a connection, counted against
 *                      3.3.0 (Huly QB-1284). False where the object cannot know -- a transport never started --: the
 *                      call stays there. A mode the application changed after the start is not known: the closer
 *                      reads with a per-call `MSG_DONTWAIT`, whatever the mode.
 */
template <typename Transport>
QB_NOINLINE QB_COLD void
end_transport(Transport &transport, bool ended_by_peer, [[maybe_unused]] bool complete, qb::duration linger,
              [[maybe_unused]] bool nonblocking = false) noexcept {
    detail::end_cut_stream(transport, complete); // output dropped since the stream was judged (a hook that queued more)
    const bool by_alert = detail::ended_by_alert(transport);
    if (ended_by_peer && !by_alert) {
        if constexpr (requires { transport.close(); })
            qb::detail::end_and_close(transport);
        else if constexpr (qb::has_disconnect<Transport>)
            static_cast<void>(transport.disconnect());
        return;
    }
    using handle_type = std::remove_cv_t<decltype(qb::io::invalid_socket)>;
    if constexpr (requires {
                      { transport.native_handle() } -> std::same_as<handle_type>;
                  }) {
        const handle_type handle = transport.native_handle();
        if (handle == qb::io::invalid_socket)
            return;
        // A datagram transport (`keep_descriptor`), whether or not it can give its descriptor away: kept AS IT IS. A
        // shutdown tells no peer anything, and a socket that takes it refuses the object's sends once started again.
        if (linger < qb::duration::zero())
            return;
        // qb's stream socket, or a class built on it, which gives its descriptor away: not a listening socket, nor a
        // transport of the program's own, whatever members it declares.
        if constexpr (qb::detail::derives_from<qb::io::tcp::socket, Transport>) {
            // A TLS stream this object wrote whole is ended for the peer while the descriptor is still the
            // transport's: one alert, never awaited -- on a socket made non-blocking first, as the closer makes it (a
            // transport never started may still block, and a full send buffer must not hold the close). A stream it
            // cut is not: nothing is written once the descriptor is released.
            if constexpr (tls_transport<Transport>) {
                if (complete) {
                    nonblocking = nonblocking || qb::io::socket::set_nonblocking(handle, true) == 0; // the closer knows it too
                    if (nonblocking) // else nothing is written: disconnect(), below, records the end of the session
                        static_cast<void>(qb::detail::tls_part(transport).close_notify());
                }
            }
            // The transport lets go of the descriptor first (a TLS socket detaches its SSL object from it there),
            // then is closed as the peer-ended path closes it: it finds no descriptor, and the object keeps nothing
            // that names a number the loop will close and the system hand out again.
            const handle_type released = [&transport] {
                if constexpr (tls_transport<Transport>)
                    return qb::detail::tls_part(transport).release_handle();
                else
                    return qb::detail::class_part<qb::io::tcp::socket>(transport).release_handle();
            }();
            if constexpr (qb::has_disconnect<Transport>)
                static_cast<void>(transport.disconnect());
            if constexpr (requires { transport.close(); })
                transport.close();
            close_after_peer(released, linger, nonblocking, by_alert);
        } else {
            static_cast<void>(::shutdown(handle, QB_SD_SEND)); // the FIN leaves after what is queued
        }
    }
}

/**
 * @brief A transport of the application's own that wraps qb's TLS socket and forwards its record: it says so by naming
 *        the type of qb's codes.
 * @details @code
 * class Wrapped {
 *     qb::io::tcp::ssl::socket tls_;
 * public:
 *     using tls_failure_type = qb::io::ssl::error; // the two members below are the record's
 *     std::error_code tls_failure() const noexcept { return tls_.tls_failure(); }
 *     std::string     tls_failure_message() const { return tls_.tls_failure_message(); }
 *     // ... the operations of a transport's socket
 * };
 * @endcode
 *          The members alone are not enough: a class written before qb had the record may have one of these names for
 *          a purpose of its own. A class derived from qb's socket needs no line, and its record is that socket's.
 */
template <typename Transport>
concept forwards_tls_record = requires { requires std::same_as<typename Transport::tls_failure_type, qb::io::ssl::error>; };
template <typename Transport>
concept keeps_tls_record = forwards_tls_record<Transport> || tls_transport<Transport>;

/// What `tls_failure()` and `tls_failure_message()` are asked of: the wrapper that says it forwards them, or qb's socket.
struct tls_record_fn {
    template <keeps_tls_record Transport>
    [[nodiscard]] constexpr auto const &
    operator()(Transport const &transport) const noexcept {
        if constexpr (forwards_tls_record<Transport>)
            return transport;
        else
            return qb::detail::tls_part(transport);
    }
};
inline constexpr tls_record_fn tls_record{};

/// Whether a transport is a TLS one, which tells its failures with the marker: one that keeps the record, or whose
/// `is_secure()` is the constant true -- a wrapper of the application's own that does not say that it forwards it.
template <typename Transport>
concept tells_tls_failures =
    keeps_tls_record<Transport> || requires { requires std::bool_constant<static_cast<bool>(Transport::is_secure())>::value; };

/**
 * @brief The event of an end whose call left the TLS marker (`ssl::failure_marker`): the transport's record --
 *        `tls_failure()` and OpenSSL's reason, `tls_failure_message()` -- where it gives one; else
 *        `std::errc::protocol_error` in `std::generic_category()`, a protocol error by name on every platform -- a
 *        transport of the application's own that wraps the TLS socket and does not say that it forwards them
 *        (`forwards_tls_record`), a TLS socket with no record. Never throws: a message that cannot be built leaves the
 *        event with its `error_code` and an empty `message`, and the end is told all the same. Out of line: failure
 *        paths alone.
 */
template <typename Transport>
QB_NOINLINE QB_COLD auto
failure_told([[maybe_unused]] Transport const &transport, int reason) noexcept -> event::disconnected {
    event::disconnected told{reason, std::make_error_code(std::errc::protocol_error)};
    if constexpr (keeps_tls_record<Transport>) {
        try {
            if (std::error_code const failure = tls_record(transport).tls_failure()) {
                told.error_code = failure;
                told.message    = tls_record(transport).tls_failure_message();
            }
        } catch (...) {
            // the record's text could not be built: the end is told with its code alone
        }
    }
    return told;
}

/**
 * @brief The event that tells a connection's end: its reason, and the error of the call that ended it -- the system's,
 *        or, over TLS, what TLS recorded (Huly QB-1284).
 * @details A TLS transport that recorded a failure -- a handshake that did not complete, a TLS error, a stream cut
 *          without the peer's `close_notify` (`ssl::error::stream_truncated`) -- left the thread's error at its marker in
 *          the call that met it (`ssl::failure_marker`), and the io object kept that as the call's own error where it
 *          keeps one: a read that failed with no reason and its protocol ok, a write the socket refused. There, and
 *          only there, the event carries the transport's `error_code` and OpenSSL's reason in `message`
 *          (`failure_told()`): never for a lingering close or an end a reason made, which tell no call's error. A
 *          transport tells its record through two members, `tls_failure()` and `tls_failure_message()`; only a TLS one
 *          (`tells_tls_failures`) is asked: any other error, and any of a plain transport -- its EPROTO the system's
 *          --: `with_error()`, as before -- no reason and no error, the peer's clean end.
 */
template <typename Transport>
[[nodiscard]] event::disconnected
disconnected_of([[maybe_unused]] Transport const &transport, int reason, int system_error) {
    if constexpr (detail::tells_tls_failures<Transport>) { // a plain transport's EPROTO is the system's
        if (system_error == qb::io::ssl::failure_marker) [[unlikely]]
            return detail::failure_told(transport, reason);
    }
    return event::disconnected::with_error(reason, system_error);
}

} // namespace qb::io::async::detail

#endif // QB_IO_ASYNC_TEARDOWN_H
