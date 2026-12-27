/**
 * @file qb/io/async/quic/endpoint.h
 * @brief QB-native QUIC endpoint contract.
 */

#ifndef QB_IO_ASYNC_QUIC_ENDPOINT_H_
#define QB_IO_ASYNC_QUIC_ENDPOINT_H_

#include <algorithm>
#include <array>
#include <cerrno>
#include <concepts>
#include <cstdint>
#include <list>
#include <exception>
#include <initializer_list>
#include <iterator>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <qb/system/container/unordered_set.h>
#include <qb/utility/branch_hints.h> /* QB_NOINLINE, QB_COLD */
#include "../../uri.h"
#include "../../udp/socket.h"
#include "../../quic.h"
#include "../event/io.h"
#include "../event/timer.h"
#include "../listener.h"
#include "../teardown.h" /* detail::log_handler_exception (Huly QB-1283) */
#include "events.h"
#include "stream.h"

namespace qb::io::async::quic {

namespace detail {
/// The events the endpoint tells: its own nine types, and no type of the program's. What the endpoint's member
/// template `dispatch(Event &&)` takes.
template <typename Event>
concept endpoint_event =
    std::same_as<Event, event::connected> || std::same_as<Event, event::connection_closed> || std::same_as<Event, event::stream_started>
    || std::same_as<Event, event::stream_data> || std::same_as<Event, event::stream_data_acked> || std::same_as<Event, event::stream_closed>
    || std::same_as<Event, event::datagram> || std::same_as<Event, event::stream_limit_raised> || std::same_as<Event, event::peer_stop_sending>;
} // namespace detail

/// A QUIC endpoint, destroyed from outside its own frames. A class derived from it that runs the program's code, then
/// reads its own state, takes a `handler_frame` around that call or says such a destruction is undefined (`handler_frame`).
class endpoint {
public:
    enum class state { idle, listening, connecting, connected, closing, closed };

private:
    qb::io::quic::settings                 _settings;
    mutable qb::io::quic::stats            _stats; ///< the last reading of the backend's figures (`stats()`)
    std::unique_ptr<qb::io::quic::backend> _backend;
    /// What a drain fetched from its backend, in the drain's frame: nearly every drain fetches nothing, and the end of
    /// that empty vector is two tests when it is in line. Under g++ its destructor is forced there with all it calls:
    /// g++ spends one inline budget a unit, and left the vector's own out of line in some -- a call and a loop's frame
    /// at every drain. clang puts it in line by itself, and forced there it cost a send more: it is left alone.
    template <typename T>
    struct fetched {
        std::vector<T> all;
#if defined(__GNUC__) && !defined(__clang__)
        [[gnu::flatten, gnu::always_inline]]
#endif
        inline ~fetched() noexcept {
        }
    };

    // The backend hands over a whole vector. Keep it intact instead of growing a queue per datagram.
    // Only a backlog needs another node. Acquire it before the backend gives up any packets;
    // keep two empty nodes for subsequent batches and drains that return nothing.
    struct packet_queue {
        using batch = std::vector<qb::io::quic::packet>;
        batch       current;
        std::size_t next = 0;
        // Live backlog first, then at most two empty nodes for the next drain.
        std::list<batch> waiting;
        std::uint8_t     spare = 0;

        void
        recycle(std::list<batch>::iterator node) noexcept {
            if (spare == 2) {
                waiting.erase(node);
            } else {
                waiting.splice(waiting.end(), waiting, node);
                ++spare;
            }
        }

        [[nodiscard]] bool
        empty() const noexcept {
            return current.empty();
        }
        qb::io::quic::packet const &
        front() const noexcept {
            return current[next];
        }
        /// The backend's packets, taken behind what waits; returns whether datagrams wait now. Nothing waits at nearly
        /// every drain, and many find nothing: those two tests are in line -- out of line, each drain paid a call and a
        /// frame for them --, a batch's adoption and a backlog's own steps are not. The way that found a batch answers
        /// with what its adoption returned: answered from the batch's bounds, clang kept both across the batch's
        /// destructor and compared them again; and with the adoption in line the two ways out shared that destructor,
        /// which a drain that found nothing then ran whole.
        QB_GNU_ALWAYS_INLINE bool
        take(qb::io::quic::backend &source) {
            if (!empty()) [[unlikely]] {
                take_behind_a_backlog(source);
                return true;
            }
            fetched<qb::io::quic::packet> packets{source.drain_packets()};
            if (packets.all.empty())
                return false;
            return adopt(packets.all);
        }
        /// The batch the backend handed over becomes the queue's, whole: nothing waited. True: datagrams wait.
        QB_NOINLINE bool
        adopt(batch &packets) noexcept {
            current = std::move(packets);
            return true;
        }
        QB_NOINLINE QB_COLD void
        take_behind_a_backlog(qb::io::quic::backend &source) {
            if (spare == 0) {
                waiting.emplace_back();
            } else {
                --spare;
            }
            auto slot = waiting.end();
            std::advance(slot, -static_cast<std::ptrdiff_t>(spare) - 1);
            try {
                *slot = source.drain_packets();
            } catch (...) {
                recycle(slot);
                throw;
            }
            if (slot->empty())
                recycle(slot);
        }
        void
        pop_front() noexcept {
            if (++next < current.size()) {
                // A blocked suffix must not keep the payload of every datagram already written.
                std::vector<std::byte>().swap(current[next - 1].payload);
                return;
            }
            next = 0;
            if (waiting.size() == spare) {
                current.clear();
            } else {
                current = std::move(waiting.front());
                recycle(waiting.begin());
            }
        }
        void
        clear() noexcept {
            current.clear();
            waiting.clear();
            spare = 0;
            next  = 0;
        }
    } _pending_udp_packets;
    qb::io::udp::socket          _socket;
    qb::io::endpoint             _local_endpoint;
    qb::io::async::event::io    *_io_event    = nullptr;
    qb::io::async::event::timer *_timer_event = nullptr;
    // The backend's deadline the timer was last armed at by a drain that completed (arm_after_a_drain()), while it is
    // armed: max() when anything else armed it (start_timer()). A drain that finds the deadline where it was arms nothing.
    std::chrono::steady_clock::time_point _armed_for   = std::chrono::steady_clock::time_point::max();
    state                                 _state       = state::idle;
    bool                                  _server_role = false;
    bool                                  _open        = false;
    // Non-reentrant event-dispatch guard (see drain_backend_events): set while the dispatch loop runs, a send, credit or
    // reset from a handler re-enters it and only raises `_drain_events_again`, for the outermost loop to drain after it.
    bool _draining_events        = false;
    bool _drain_events_again     = false;
    bool _credit_packets_pending = false;
    bool _read_packets_owed      = false; ///< a read's events are being told, its packets not yet drained (`handle_io()`)
    // fail_transport() closed the socket and told the close (Huly QB-1283): nothing can be sent any more,
    // and close() closes nothing of the backend again -- its CONNECTION_CLOSE, written on the closed socket, failed the
    // transport again and told the close a second time, and the backend's own close event a third.
    bool _transport_failed = false;
    // A server's listener close -- connection 0's -- was told: a fact recorded where it is dispatched, never inferred
    // from the state, which close() sets before its close is told (Huly QB-1284). Cleared at each start.
    bool _listener_close_told = false;
    // A start returned on the backend in place since it was put there or its generation began: the endpoint's own, or the
    // program's, once the backend said so (`handed_over_started()`, Huly QB-1389). The calls that address a connection and
    // close() reach only such a backend -- closed after a start that did not start, a fresh native one reported the close of
    // a connection it never had (Huly QB-1283). Never set with no backend in place: read alone.
    mutable bool _backend_started = false;
    // Whether the backend in place is the program's to start, and so asked whether it did: from its placing, until a start of
    // the endpoint's own returns on it, until the generation that the program began on it ends (`its_generation_ended()`), or
    // until it refuses a start and does not say whether another returned. A start of the endpoint's own alone serves it then.
    bool _ask_the_backend = true;
    bool _starting        = false; ///< A start owns the transport until its outcome is known, including under `dispatch(backend_replaced)`.
    // The packet drains that failed since one last completed: a failure that follows a failure leaves its retry to the
    // timer -- asked of the writable event, a drain failing again before anything moved spun (Huly QB-1283) --,
    // armed no later than a backoff this count lengthens (`packet_drain_retry()`): left to the backend's expiry
    // -- the idle one, with nothing in flight --, the connection closed with its data unsent, and a backend with no
    // deadline was never tried again.
    std::uint32_t _packet_drain_failures = 0;
    // A client's close, reported by the backend in place, was told: what that backend still holds is what its close
    // left -- a refused datagram of it is dropped, its timeouts are served no more, its transport released without a
    // word (Huly QB-1283). A backend put in place since -- `set_backend()`, a start --
    // clears it.
    bool _client_close_told = false;
    // ... and the SOCKET that close left: a refused datagram of what it left is dropped and its failed read releases
    // it, without a word -- until that socket closes, or a set_backend() has written what the close left and handed the
    // socket to the new backend (Huly QB-1283: one flag for both, a set_backend() after the told close
    // cleared it, and the old socket's flush told it again; kept past it, the rules silenced the new
    // backend).
    bool _socket_close_told    = false;
    bool _native_backend_owned = false;
    // A set_backend() on a closed endpoint was refused the memory of its take-out: `_connected_peers` still lists the
    // peers of the backend it replaced, each one's close owed (`tell_the_peers_closes()`, Huly QB-1284).
    bool _peers_close_owed = false;
    // The listener's close's code space, beside its other remembered fields.
    qb::io::quic::close_code_space _listener_close_space = qb::io::quic::close_code_space::none;
    // The backend's event drains in a row that failed -- a server's events given back: the timer is armed no later than
    // a backoff they lengthen, whoever arms it, until one completes (Huly QB-1283: nothing drained them again before
    // the connection's own deadline, the idle one). On a closed socket too: the closes a close() could not tell are told
    // by the timer (Huly QB-1284).
    std::uint32_t _event_drain_failures = 0;
    // The timer passes in a row that held a failure and left the backend's deadline in the past: the next waits a
    // backoff they lengthen (`retry_a_failed_pass()`), until the instant the last of them set: computed
    // from now at each arm, a read's drain under traffic denser than the backoff pushed it on for ever, and the pass
    // never ran -- ngtcp2's expiry, its idle close and its retransmissions with it.
    std::uint32_t                         _timer_failures = 0;
    std::chrono::steady_clock::time_point _timer_retry_at{};
    // Moved by each end of what connection 0, or a server's connection ids, name -- the
    // transport's failure (fail_transport()), the dispatched close of a client's connection, a
    // backend replaced or started again after its close (set_backend(), a connect() or listen()
    // on a closed endpoint) --: a drain stops dispatching the batch it holds once it moved -- a
    // connect() from the close's own handler started another connection, and the rest of the old
    // batch went into its registry (Huly QB-1283) --, and an operation that began on the old
    // connection acts on nothing of the new one (`transport_epoch()`). A server's listener close
    // does not move it: its batch carries the close of every connection that ended with it.
    std::uint64_t _transport_epoch = 0;
    // close() running: a connect() or a listen() from a handler it tells is refused -- close() ends what was started
    // under it (end_close() closes its socket) (Huly QB-1283). A start telling the closes it kept
    // refuses nothing: it tells them once its outcome is known, as a drain does.
    std::uint32_t _closing_depth = 0;
    // The last listener close told (`{0}` of a server): what a close made for a connection whose own close its backend
    // never reported carries.
    qb::io::quic::disconnect_reason _listener_close_reason = qb::io::quic::disconnect_reason::application_close;
    // Server role: the connections that reported `connected` and have not closed, so connection id 0
    // -- what the single-argument forms pass -- can address the sole one by its real id. Kept past the endpoint's own
    // close until each one's close is told -- by the close's drain, or by the next start (restart_after_close()).
    // A hash set of the ids and their XOR, which is the sole peer's id when the set holds one (Huly QB-1284).
    struct peer_set {
        qb::unordered_flat_set<std::uint64_t> ids; ///< allocates when an insert grows it, never on an erase or a clear
        std::uint64_t                         xor_of_ids = 0;

        bool
        add(std::uint64_t id) {
            if (!ids.insert(id).second)
                return false;
            xor_of_ids ^= id;
            return true;
        }
        bool
        remove(std::uint64_t id) noexcept {
            if (ids.erase(id) == 0)
                return false;
            xor_of_ids ^= id;
            return true;
        }
        void
        clear() noexcept {
            ids.clear();
            xor_of_ids = 0;
        }
        [[nodiscard]] std::size_t
        size() const noexcept {
            return ids.size();
        }
        [[nodiscard]] bool
        empty() const noexcept {
            return ids.empty();
        }
        [[nodiscard]] bool
        contains(std::uint64_t id) const noexcept {
            return ids.find(id) != ids.end();
        }
        /// The sole peer's id; 0 when there is none or several.
        [[nodiscard]] std::uint64_t
        sole() const noexcept {
            return ids.size() == 1 ? xor_of_ids : 0;
        }
        /// One of them, whichever: the set is not empty.
        [[nodiscard]] std::uint64_t
        any() const noexcept {
            return *ids.begin();
        }
        /// The ids in ascending order: one sort, where the closes made from the set need their order.
        [[nodiscard]] std::vector<std::uint64_t>
        in_id_order() const {
            std::vector<std::uint64_t> sorted(ids.begin(), ids.end());
            std::sort(sorted.begin(), sorted.end());
            return sorted;
        }
    } _connected_peers;
    // The closes left to tell (Huly QB-1283): kept by a start after a close, or by a set_backend()
    // after one -- each connection of a server told connected and not told closed, always told --, and
    // the endpoint's own (`own`): a client's connection, a server's listener, a failed transport's
    // close queued behind kept ones. A backend start that returns supersedes the own ones and removes
    // them. Told in order, in place -- `_pending_told` counts those the telling under way took --, by
    // the outermost drain first, or by a start at the top level once its outcome is known.
    struct pending_close {
        qb::io::quic::backend_event event;
        bool                        own = false;
    };
    std::vector<pending_close> _pending_closes;
    std::size_t                _pending_told = 0;
    // A start made from the handler of a close the endpoint tells, whose transport fails before that handler returns --
    // its first datagram, or a send right after, refused: an address it cannot reach --, has its close told at a later
    // pass of the loop, never by the telling under way (Huly QB-1284): a client that started again from each such close
    // was told every close inside the call that told the first -- recursing in 3.3.0, until the stack overflowed. They
    // are the last `_deferred_closes` of `_pending_closes`, left out of `closes_pending()` until the endpoint's timer --
    // armed at once for them --, a start or a `close()` lets them go (`begin_a_generation()`). Any other close is told by
    // the telling under way. A `close()` lets them go and its drain tells them; a start once its outcome is known. A
    // program that, from each such close's handler, starts again and then closes lets each go with that `close()`, told
    // one after another in the call that told the first, for as long as the program goes on, where 3.3.0 recursed.
    // A class's own `fail_transport()` from a close's handler, with no start made there, is told as before.
    std::size_t   _deferred_closes       = 0;
    std::uint32_t _closes_being_told     = 0; ///< `connection_closed` handlers of this endpoint on the stack
    std::uint32_t _started_under_a_close = 0; ///< the depth of the one of them that began the generation in place; 0: none
    /// A `connection_closed` being told: the generation its handler starts is that handler's until it returns.
    struct telling_a_close {
        endpoint &owner;
        explicit telling_a_close(endpoint &ep) noexcept
            : owner(ep) {
            ++ep._closes_being_told;
        }
        telling_a_close(telling_a_close const &)            = delete;
        telling_a_close &operator=(telling_a_close const &) = delete;
        ~telling_a_close() noexcept {
            if (owner._started_under_a_close > --owner._closes_being_told) // the handler that began it returned
                owner._started_under_a_close = 0;
        }
    };
    // The ordinary batch stays in its drain's frame. On a failed peer insertion the endpoint takes that batch into
    // _batch for the next drain to retry, from the event _batch_at: _batch holds events only then, and the event drains
    // are failing (`_event_drain_failures`) for as long as it does.
    std::vector<qb::io::quic::backend_event> _batch;
    std::size_t                              _batch_at = 0;
    // The batch being told, named while its handlers run and no longer: three words in the frame of the function that
    // tells it (`tell_batch()`). `at` is the event whose handler runs: a close or a start under that handler finds the
    // batch's rest after it. `until` is how far the events are told in a row, the one word the loop reads an event:
    // what the rest of the batch must read -- a handler's work moved the epoch, failed the transport or closed the
    // endpoint; the endpoint destroyed is among them, its destructor closes -- brings it back to the batch's first event
    // (`end_the_row()`), and from there the loop reads its frame's mark, the epoch and the filters before each event
    // (Huly QB-1284: one flag for the three was read at each event, beside the mark and the batch's bound).
    struct telling {
        std::vector<qb::io::quic::backend_event> *batch;
        qb::io::quic::backend_event              *at;
        qb::io::quic::backend_event              *until;
    };
    telling      *_telling             = nullptr;
    std::uint64_t _listener_close_code = 0;
    // Drains of this endpoint on the stack, their reap and `drained`
    // included: what a start from those handlers keeps, or a start under a drain
    // run from them, is the outermost drain's, which passes again after them.
    std::uint32_t _drain_depth = 0;
    std::uint32_t _call_depth  = 0; ///< the calls open on the endpoint (_held, below)
    // What a dispatch threw, held until the outermost call of this endpoint is done (`call_scope`, Huly QB-1283): the
    // exception, the label of what threw it, and the number of calls open on the endpoint.
    std::exception_ptr _held;
    char const        *_held_by = nullptr;

public:
    /**
     * @brief One call of this endpoint that drains or dispatches: what a dispatch under it throws goes on from its end,
     *        and from the outermost one only (Huly QB-1283).
     * @details Every dispatch the endpoint makes -- an event to its handlers, the credit drain, the reap, a failed
     *          transport's close, the backend's own `drain_events()` -- HOLDS what it throws instead of unwinding: the
     *          first exception, a later one logged; unwound at once, it left the endpoint's own work half done. Every
     *          public call that drains or dispatches opens a scope and finishes it last: the outermost one's `finish()`
     *          lets the held exception go on; a call made under a dispatch, or another call, never does. A layer with
     *          work of its own after its calls opens a scope around them and finishes it after that work (qbm-http's
     *          HTTP/3 connection does). An outermost scope not finished -- an exception already unwinding through it --
     *          logs what it held. One call's scope: an automatic object of the function that makes the call, which does not
     *          suspend under it -- kept across a `co_await`, the endpoint destroyed meanwhile stops the process as the
     *          scope ends (`handler_frame`). It is a
     *          frame of the endpoint (`handler_frame` says what that means): at its end it first reads its own mark in the
     *          endpoint's chain of live frames, and stops the process there if the endpoint was destroyed under it, before
     *          anything of the endpoint is touched (Huly QB-1284).
     */
    class call_scope {
    public:
        explicit call_scope(endpoint &owner) noexcept
            : _owner(owner)
            , _outermost(owner._call_depth == 0)
            , _frame(owner._frames) {
            ++owner._call_depth;
        }
        call_scope(call_scope const &)            = delete;
        call_scope &operator=(call_scope const &) = delete;
        call_scope(call_scope &&)                 = delete;
        call_scope &operator=(call_scope &&)      = delete;

        ~call_scope() noexcept {
            if (!_open)
                return;
            _frame.leave(); // the stop, if the endpoint was destroyed under it: before anything of it is touched
            --_owner._call_depth;
            if (_outermost && _owner._held) [[unlikely]]
                _owner.drop_held("logged: the call it was held for ended without it");
        }

        /// The call's own work is done: the outermost call lets what a dispatch under it threw go on, from here. During
        /// an unwinding -- a destructor that closes the endpoint -- it is logged instead: a second exception would end
        /// the process.
        void
        finish() {
            if (!_open)
                return;
            _frame.leave(); // the stop, if the endpoint was destroyed under it: before anything of it is touched
            _open = false;
            --_owner._call_depth;
            if (_outermost && _owner._held) [[unlikely]] {
                if (std::uncaught_exceptions() != 0) {
                    _owner.drop_held("logged: std::uncaught_exceptions() != 0 -- a destructor during an unwinding");
                    return;
                }
                _owner._held_by = nullptr;
                std::rethrow_exception(std::exchange(_owner._held, nullptr));
            }
        }

        /// Whether no other call of the endpoint is open under this one: its `finish()` is the one that lets a held
        /// exception go on.
        [[nodiscard]] bool
        outermost() const noexcept {
            return _outermost;
        }

    private:
        endpoint              &_owner;
        const bool             _outermost;
        detail::endpoint_frame _frame; ///< its node in the endpoint's chain of live frames: its mark is read first
        bool                   _open = true;
    };

private:
    /// From the `catch (...)` of a dispatch: the first exception is held for the outermost call, a later one logged
    /// with its own label. Every dispatch runs under a call's scope; one that did not would be logged.
    QB_NOINLINE QB_COLD void
    hold(char const *label) noexcept {
        if (_call_depth == 0) [[unlikely]] {
            qb::io::async::detail::log_handler_exception(label, "no call of the endpoint is open to let it go on");
            return;
        }
        if (!_held) {
            _held    = std::current_exception();
            _held_by = label;
        } else
            qb::io::async::detail::log_handler_exception(label, "the first exception held goes on");
    }

    /// The held exception logged with the label of what threw it, and let go.
    QB_NOINLINE QB_COLD void
    drop_held(char const *outcome) noexcept {
        const std::exception_ptr held = std::exchange(_held, nullptr);
        char const *const        by   = std::exchange(_held_by, nullptr);
        try {
            std::rethrow_exception(held);
        } catch (...) {
            qb::io::async::detail::log_handler_exception(by ? by : "a QUIC endpoint's dispatch", outcome);
        }
    }

protected:
    virtual void
    dispatch(event::connected const &) {}
    virtual void
    dispatch(event::connection_closed const &) {}
    virtual void
    dispatch(event::stream_started const &) {}
    virtual void
    dispatch(event::stream_data const &) {}
    virtual void
    dispatch(event::stream_data_acked const &) {}
    virtual void
    dispatch(event::stream_closed const &) {}
    virtual void
    dispatch(event::datagram const &) {}
    virtual void
    after_dispatch_events() {}
    virtual void
    dispatch(event::drained const &) {}
    virtual void
    dispatch(backend_replaced const &) noexcept {}

    [[nodiscard]] qb::io::quic::stream_direction
    stream_direction(std::uint64_t id) const noexcept {
        return (id & 0x2u) == 0 ? qb::io::quic::stream_direction::bidirectional : qb::io::quic::stream_direction::unidirectional;
    }

    [[nodiscard]] qb::io::quic::stream_origin
    stream_origin(std::uint64_t id) const noexcept {
        const bool server_initiated = (id & 0x1u) != 0;
        return server_initiated == _server_role ? qb::io::quic::stream_origin::local : qb::io::quic::stream_origin::remote;
    }

    /// Whether this endpoint listens -- its last `listen()` or `connect()` says, and before any a `server` does, whose backend
    /// the program may have started: which streams it opens, and so which half of a unidirectional stream is its own (the
    /// facades' `io_handler::halves_of()`; a `connector` may listen).
    [[nodiscard]] bool
    server_role() const noexcept {
        return _server_role;
    }

    // Connection id 0 is "the" connection. A client's backend takes it as is; on a server it is the sole
    // connected peer, or 0 again -- no connection -- when there is none or several.
    [[nodiscard]] std::uint64_t
    connection_for(std::uint64_t connection_id) const noexcept {
        if (connection_id != 0 || !_server_role) [[likely]]
            return connection_id;
        return _connected_peers.sole();
    }

    void
    ensure_backend() {
        if (_backend)
            return;
        if (!qb::io::quic::available())
            throw std::runtime_error(qb::io::quic::unavailable_reason());
        _backend              = qb::io::quic::make_native_backend();
        _native_backend_owned = true;
        if (!_backend)
            throw std::runtime_error("No QUIC backend is attached to this endpoint.");
    }

    /// 3.3.0's name for the first step of a start on a closed endpoint, kept for a class written against 3.3.0 that
    /// calls it before it starts again: that step as it is today (`restart_after_close()`), under a call of its own,
    /// the closes it keeps told as it ends -- as the start that follows would tell them. Two things differ from 3.3.0,
    /// which only replaced a native backend the endpoint owned: what the backend still held of the connections before
    /// is taken out here, for a backend of the program's too, and the epoch moves. The start that follows makes the
    /// step again, on nothing. On an endpoint that is not closed: nothing, as in 3.3.0.
    void
    refresh_native_backend_after_close() {
        if (_state != state::closed)
            return;
        bool        ended = false; // the mark of this call
        marked_call call{*this, ended};
        try {
            const starting guard{_starting};
            restart_after_close();
        } catch (...) {
            tell_what_the_start_left();
            throw;
        }
        tell_what_the_start_left();
        call.finish();
    }

    // From here to the next `protected:`, what no class derived from the endpoint is given: the names 3.3.0 did not have
    // and that are nobody's API are private -- a program's own function, variable or type of one of those names, used
    // inside its class, is its own or is refused aloud, never taken for the endpoint's in silence (Huly QB-1284).

private:
    /**
     * @brief A `listen()` or `connect()` on a closed endpoint begins another generation of what the connection ids name
     *        (Huly QB-1283).
     * @details A close() under a dispatch leaves its closes to that dispatch's drain, and a start from the same handler
     *          came before it: the backend it replaced took them with it -- no close told, and what was built on those
     *          connections (qbm-http's HTTP/3 connections, whose ids the next backend gives again) stayed --, and a
     *          start from the listener's close's handler cut short the batch that carried its connections' closes. What
     *          a read left the backend to write is written first and what the close left released
     *          (`release_closed_transport()`): the take-out keeps what that write queues -- a fatal write's close. What
     *          the backend still holds of the generation before, and what the batch the drain tells still carries, are
     *          taken out then -- an allocation failing there leaves them in place, the next start takes them out:
     *          - each connection of a server that was told connected and not told closed keeps its close -- the one its
     *            backend reported, or one made here (`application_close`) when none came -- and the next drain tells
     *            it, before anything of the new generation. Never under the handler that started again: told there,
     *            under the dispatch of one of those connections, a close ended the connection whose dispatch was on the
     *            stack (the drain's rule) -- the HTTP/3 server cancelled the request whose route was rotating its
     *            certificate;
     *          - the endpoint's own close -- a client's connection, a server's listener -- is kept too, first, as its
     *            own: superseded by the first backend start that returns, whose own failure a close told after it would
     *            read as (qbm-http's HTTP/3 client gave up the connection its redial was starting, Huly QB-1246), and
     *            told when none did -- the start returned false or threw before its backend
     *            started;
     *          - the rest is dropped: what else was held is of connections that are gone -- a backend started again
     *            told it on the next connection.
     *          Then the epoch moves and `backend_replaced` clears what was built on the old connections -- for a
     *          backend started again too: the sessions of a close it superseded stayed in the registry --, and an owned
     *          native backend is replaced. The closes kept are told after the start's outcome
     *          (`tell_what_the_start_left()`).
     */
    void
    restart_after_close() {
        if (_state != state::closed)
            return;
        release_closed_transport(); // what a read owes written, then what the close left: before the take-out
        take_out_previous_generation(_backend.get());
        _backend_started = false;
        replaced_backend();
        if (_native_backend_owned) {
            auto fresh = qb::io::quic::make_native_backend();
            let_go(its_socket::kept, &fresh); // the old one, in `fresh` from here, goes with it
            _ask_the_backend = true;          // no start returned on it yet, whoever makes the next
        }
    }

    /// The take-out of `restart_after_close()` -- also `set_backend()`'s on a closed endpoint: what
    /// the backend still holds of the generation before and what the rest of the drain's batch carries. A server's
    /// connections told connected and not told closed keep their close; the endpoint's own close is kept before them,
    /// as its own, unless one is kept already -- all of it after every close an older generation left untold;
    /// the rest is dropped; the connected peers are cleared. The closes left to a later pass are let go first, told
    /// before anything of the new generation -- by the start's outcome when the rest fails. Everything else that can
    /// throw -- the allocations, the backend's drain (`from`: the backend the generation ran on) -- comes before
    /// anything moves: a failure leaves it all for the next take-out.
    void
    take_out_previous_generation(qb::io::quic::backend *from) {
        let_deferred_closes_go(); // told before anything of the new generation, as every close a generation left
        const bool                       server = _server_role;
        const std::vector<std::uint64_t> peers  = server ? _connected_peers.in_id_order() : std::vector<std::uint64_t>{};
        std::vector<bool>                kept(peers.size());
        _pending_closes.reserve(_pending_closes.size() + peers.size() + 1); // every move below is noexcept
        std::vector<qb::io::quic::backend_event> held;
        if (from)
            held = from->drain_events();
        auto       reason = _listener_close_reason;
        auto       code   = std::pair{_listener_close_code, _listener_close_space}; // and its space (Huly QB-1284)
        const auto untold = static_cast<std::ptrdiff_t>(_pending_told);             // where the untold ones begin
        const auto first  = static_cast<std::ptrdiff_t>(_pending_closes.size());    // where this take-out's begin
        bool       own    = std::any_of(_pending_closes.begin() + untold, _pending_closes.end(), [](pending_close const &c) { return c.own; });
        // The batch's rest is older than what the backend still holds: taken first.
        const auto take = [&](qb::io::quic::backend_event &event) noexcept {
            if (event.type != qb::io::quic::backend_event::kind::connection_closed)
                return;
            if (event.connection_id == 0) { // the endpoint's own: a client's connection, a server's listener
                if (server) {
                    reason = event.connection_reason;
                    code   = {event.error_code, event.code_space};
                }
                if (!std::exchange(own, true))
                    _pending_closes.insert(_pending_closes.begin() + first, pending_close{std::move(event), true}); // first
                return;
            }
            if (!server)
                return;
            const auto at = std::lower_bound(peers.begin(), peers.end(), event.connection_id);
            if (at == peers.end() || *at != event.connection_id)
                return; // never told connected
            const auto peer = static_cast<std::size_t>(at - peers.begin());
            if (kept[peer])
                return; // its close reported twice: told once
            kept[peer] = true;
            _pending_closes.push_back(pending_close{std::move(event), false});
        };
        // The batch a drain is telling, from the event after the one whose handler runs. A batch kept between drains
        // holds nothing for a take-out: close() tells it first, and a failed transport told every peer's close itself.
        if (_telling)
            for (auto *event = _telling->at + 1, *const end = _telling->batch->data() + _telling->batch->size(); event != end; ++event)
                take(*event);
        for (auto &event : held)
            take(event);
        for (std::size_t i = 0; i < peers.size(); ++i) {
            if (kept[i])
                continue;
            qb::io::quic::backend_event made; // its backend reported none: the listener's close ended it
            made.type              = qb::io::quic::backend_event::kind::connection_closed;
            made.connection_id     = peers[i];
            made.connection_reason = reason;
            set_code(made, code.first, code.second);
            _pending_closes.push_back(pending_close{std::move(made), false});
        }
        _connected_peers.clear();
        _peers_close_owed = false;
    }

    /// Whether closes are left to tell. None kept is the answer of nearly every drain: read first, without the count.
    [[nodiscard]] bool
    closes_pending() const noexcept {
        return !_pending_closes.empty() && closes_left_to_tell();
    }
    /// Its count, out of line: only a start, a set_backend() or a failed transport after connections keeps any.
    [[nodiscard]] QB_NOINLINE QB_COLD bool
    closes_left_to_tell() const noexcept {
        return _pending_told + _deferred_closes < _pending_closes.size();
    }

    /// The closes a start under a close's handler left to a later pass (`_deferred_closes`), let go: told by whoever
    /// tells closes next, in their order.
    void
    let_deferred_closes_go() noexcept {
        _deferred_closes = 0;
    }

    /// A backend start returned: the endpoint's own closes not yet told are superseded -- told after it, they read as
    /// its own failure (Huly QB-1283: a start that failed, then one that started, told the old close on
    /// the new connection; a start whose backend started, then threw, told it on a started endpoint).
    void
    supersede_own_closes() noexcept {
        _pending_closes.erase(std::remove_if(_pending_closes.begin() + static_cast<std::ptrdiff_t>(_pending_told), _pending_closes.end(),
                                             [](pending_close const &c) { return c.own; }),
                              _pending_closes.end());
    }

    /**
     * @brief The end of a start after a close (Huly QB-1283): what it left to tell is told once
     *        its outcome is known -- the endpoint's own close among it unless its backend started
     *        (`supersede_own_closes()`).
     * @details Here, with no drain of this endpoint on the stack, else by that drain: in its loop, or by its pass after
     *          its reap and `event::drained`. A start from their handlers is taken, as under a drain: only
     *          the endpoint's own `close()` refuses one (a start's failure queued behind kept closes was
     *          told here with starts refused, and the book's reconnect from its handler said false).
     */
    void
    tell_what_the_start_left() {
        if (!closes_pending())
            return;
        if (_draining_events || _drain_depth > 0) {
            _drain_events_again = true;
            return;
        }
        drain_backend_events();
    }

    /// A `connection_closed` told, under `_closes_being_told` (a start its handler makes, refused at once, is told at a
    /// later pass): out of line, where the batch's other events are told in line.
    QB_NOINLINE void
    tell_a_close(const detail::endpoint_own_mark frame, qb::io::async::quic::event::connection_closed const &ev) {
        const telling_a_close telling{*this};
        tell(frame, ev);
    }

    /// A close that the backend in place reports: the listener's, or a client's, ends the generation begun on it.
    QB_NOINLINE void
    tell_a_reported_close(const detail::endpoint_own_mark frame, qb::io::async::quic::event::connection_closed const &ev) {
        if (!_server_role || ev.connection_id == 0)
            its_generation_ended();
        tell_a_close(frame, ev);
    }

    /// The closes left to tell, told in order and in place, under the frame of the drain that tells them -- with nothing
    /// of the endpoint's state moved: that state is the new generation's -- so that a backend start under one of their
    /// handlers removes the own ones still untold, and a close queued meanwhile follows the rest (Huly QB-1283). The
    /// outermost drain's only.
    void
    tell_pending_closes_under(const detail::endpoint_own_mark frame) {
        while (closes_pending()) {
            auto close = std::move(_pending_closes[_pending_told].event);
            ++_pending_told;
            try {
                tell_a_close(frame, qb::io::async::quic::event::connection_closed{
                                        close.connection_id,
                                        close.connection_reason == qb::io::quic::disconnect_reason::none
                                            ? qb::io::quic::disconnect_reason::transport_error
                                            : close.connection_reason,
                                        close.error_code, std::move(close.text), close.code_space
                                    });
            } catch (...) {
                hold("a QUIC endpoint's on(connection_closed) of a close left to tell");
            }
        }
        if (_deferred_closes == 0) [[likely]] {
            _pending_closes.clear();
        } else { // the closes left to a later pass stay, alone
            _pending_closes.erase(_pending_closes.begin(), _pending_closes.begin() + static_cast<std::ptrdiff_t>(_pending_told));
        }
        _pending_told = 0;
    }

    /// The backend replaced, or started again after its close: what named its connections is over -- the epoch moves (a
    /// drain holding its batch stops, an operation under way acts on nothing more), and a facade clears what it built
    /// on them (`backend_replaced`): a close() then connect() from a handler under a dispatch destroyed the old
    /// backend with its queued close, the rest of the old batch went into the registry, and its sessions named the new
    /// connection (Huly QB-1283).
    void
    replaced_backend() noexcept {
        ++_transport_epoch;
        end_the_row();                  // the batch being told, if any, ends
        _packet_drain_failures = 0;     // a new backend's first failure is a first
        _client_close_told     = false; // nor is it the backend whose close was told
        _timer_failures        = 0;
        // A batch kept for a later drain is of the generation that ended: dropped, unannounced. The batch being told
        // ends by the epoch that moved (tell_batch()), once the handler that runs has returned: it may still read its
        // event.
        if (!_telling || _telling->batch != &_batch)
            _batch.clear();
        _event_drain_failures = _peers_close_owed ? 1 : 0; // owed: told first by the next pass
        // set_backend() opens no call: a frame of its own.
        own_frame frame{*this};
        tell(frame.frame, backend_replaced{});
    }

    /// What a closed connection or listener left -- its socket, still bound, its watchers and the packets it had not
    /// sent: a close the backend reported leaves them -- released before the next connect() or listen() binds: a
    /// reconnect from the close's handler, the book's shape, failed at the bind after the fresh backend was in (Huly
    /// QB-1283). What a read left the backend to write is written first (`let_go()`), then what a close the backend
    /// reported left unsent (`write_what_the_close_left()`).
    void
    release_closed_transport() noexcept {
        let_go(its_socket::closed);
    }

    /// What a close left unsent -- its CONNECTION_CLOSE behind the write budget (`udp_tx_batch_size`) or an EAGAIN --,
    /// written once more before its socket closes (Huly QB-1283): cleared unsent, the peer learnt of the
    /// end by its idle timeout only -- a server's close, which writes one to every connection, dropped all that its
    /// first write did not take. What the write refuses is dropped, never a failure of the close nor of the next
    /// connection: all that is left once the socket takes no more (an EAGAIN), the one datagram a peer refused on a
    /// server -- the others still written, as `flush_udp_packets()` does --, all on a client, whose one
    /// peer refused it -- but a datagram refused for its own size, which says nothing of the peer, alone;
    /// an interrupted write is made again once.
    void
    write_what_the_close_left() noexcept {
        bool interrupted = false;
        while (_socket.is_open() && !_pending_udp_packets.empty()) {
            auto const &pkt = _pending_udp_packets.front();
            if (pkt.remote && _socket.write(pkt.payload.data(), pkt.payload.size(), pkt.remote) < 0) {
                const int error = qb::io::socket::get_last_errno();
                if (!std::exchange(interrupted, true)
                    && (error == EINTR
#ifdef _WIN32
                        || error == WSAEINTR
#endif
                        ))
                    continue;
                if (qb::io::socket::not_send_error(error) || (!_server_role && !a_datagrams_own_send_error(error)))
                    break; // the socket takes no more, or a client's one peer refused it
            }
            interrupted = false;
            _pending_udp_packets.pop_front();
        }
        _pending_udp_packets.clear();
    }

protected:
    void
    register_io_watcher() {
        if (!_socket.is_open())
            return;
        if (_io_event) {
            // close() stops the watcher but retains its registration. A later
            // connect() may have a new socket fd, so rebind and re-arm it.
            _io_event->set(_socket.native_handle(), EV_READ);
            _io_event->start();
            return;
        }
        // Defense-in-depth, symmetric with the io<> watcher-arm guards: never `ev_io_start()` an invalid
        // fd — libev would write OOB into `anfds[-1]`. Every caller binds the socket before this, so this
        // is a no-op today; it just makes the arm robust against a future caller-order refactor.
        auto &ev  = listener::current.registerEvent<qb::io::async::event::io>(*this, _socket.native_handle(), EV_READ);
        _io_event = &ev;
        _io_event->start();
    }

    void
    register_timer_watcher() {
        if (_timer_event)
            return;
        auto &ev     = listener::current.registerEvent<qb::io::async::event::timer>(*this);
        _timer_event = &ev;
    }

    void
    unregister_watchers() noexcept {
        if (_io_event) {
            auto *iface = _io_event->_interface;
            _io_event   = nullptr;
            listener::release(iface);
        }
        if (_timer_event) {
            auto *iface  = _timer_event->_interface;
            _timer_event = nullptr;
            listener::release(iface);
        }
    }

private:
    /**
     * @brief The socket of this endpoint, once bound: non-blocking, and never a broadcaster (Huly QB-1246).
     * @details qb::io::udp::socket::init() asks every socket it opens for broadcast (SO_BROADCAST). QUIC runs between two
     *          hosts: a client endpoint given a broadcast address sent its Initial to every host of the local network --
     *          on Linux, Windows and macOS once the socket has asked (on macOS, unless the interface it leaves by cannot
     *          broadcast: EADDRNOTAVAIL) -- and waited for its handshake timeout. Turned off, the system refuses that
     *          first datagram at once (EACCES, WSAEACCES), and the endpoint delivers that close inside its own connect(),
     *          as for any address it cannot reach. A server never picks a destination -- it answers the address a
     *          datagram came from --: turned off there too, it can never answer one with a broadcast.
     * @return false when the system refuses to make it non-blocking: a read of it could wait, and it serves no start (Huly
     *         QB-1414).
     */
    [[nodiscard]] static bool
    configure_socket(qb::io::udp::socket &socket) noexcept {
        if (socket.set_nonblocking(true) != 0) [[unlikely]]
            return false;
        static_cast<void>(socket.set_broadcast(false));
        return true;
    }

protected:
    /// The timer, at the backend's next deadline -- no later than `at_most` from now when given: a failed packet
    /// drain's retry (`packet_drain_retry()`). A client whose close was told has no deadline of that backend left to
    /// serve -- ngtcp2's expiry stays in the past after an idle close, and re-armed at it by every drain, the timer
    /// spun the loop until the program closed or connected again (Huly QB-1283) --; a failed drain's retry
    /// still runs, and a backend put in place since is served. In line where it is called: every packet drain ends with
    /// it, and out of line it cost that drain a call and a frame (g++ 14 left it out, one inline budget a unit).
    QB_GNU_ALWAYS_INLINE void
    arm_timer(std::optional<qb::duration> at_most = std::nullopt) {
        if (!_backend || !_timer_event)
            return;
        arm_at(_client_close_told ? std::chrono::steady_clock::time_point::max() : _backend->next_timeout(), at_most);
    }

private:
    /// arm_timer() once its deadline is read: `deadline` capped by `at_most` and a failed event drain's retry, and
    /// floored by a failing streak's instant (Huly QB-1283: so is a deadline that could not be read). In line with
    /// arm_timer(): out of line, the cap it is given travels by the stack at every drain, where no drain but a failed
    /// one has a cap.
    QB_GNU_ALWAYS_INLINE void
    arm_at(std::chrono::steady_clock::time_point deadline, std::optional<qb::duration> at_most) noexcept {
        if (!_timer_event) [[unlikely]]
            return;                                   // a derived endpoint's call, before the watcher exists or after it went
        if (_event_drain_failures > 0) [[unlikely]] { // events given back: drained again no later than its backoff
            const auto retry = backoff(_event_drain_failures - 1);
            at_most          = at_most ? std::min(*at_most, retry) : retry;
        }
        if (at_most) [[unlikely]] {
            const auto cap = std::chrono::steady_clock::now() + std::chrono::duration_cast<std::chrono::steady_clock::duration>(*at_most);
            if (cap < deadline)
                deadline = cap;
        }
        if (deadline == std::chrono::steady_clock::time_point::max()) {
            _timer_event->stop();
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        // A timer pass failing in a row: a deadline left in the past is served no sooner than the instant the streak's
        // backoff set, whoever arms -- a read's drain re-armed it at once, a failing pass at every read event
        // -- and no later: only the streak moves that instant.
        if (_timer_failures > 0 && deadline <= now && deadline < _timer_retry_at) [[unlikely]]
            deadline = _timer_retry_at;
        start_timer(deadline <= now ? qb::duration::zero() : (deadline - now)); // capped, or a streak's: no drain's to keep
    }

    /// The timer, in place, started by anything but a drain that completed: `_armed_for` names no drain's deadline then.
    QB_GNU_ALWAYS_INLINE void
    start_timer(qb::duration delay) noexcept {
        _armed_for = std::chrono::steady_clock::time_point::max();
        _timer_event->start(qb::detail::to_ev_seconds(delay));
    }

    /// arm_timer() at the end of a packet drain that completed on `from`, the backend in place: arm_at() with no cap, its
    /// two outcomes in line -- no deadline, the deadline read -- and its rules for a failing streak out of line.
    QB_GNU_ALWAYS_INLINE void
    arm_after_a_drain(qb::io::quic::backend const &from) {
        if (!_timer_event)
            return;
        const auto deadline = _client_close_told ? std::chrono::steady_clock::time_point::max() : from.next_timeout();
        if (_event_drain_failures > 0) [[unlikely]] {
            arm_in_a_streak(deadline);
            return;
        }
        if (deadline == std::chrono::steady_clock::time_point::max()) {
            // Stopped only when it is started, or its callback waits (a stop cancels that too): else the call does nothing.
            if (_timer_event->is_active() || _timer_event->is_pending())
                _timer_event->stop();
            return;
        }
        if (deadline == _armed_for && _timer_event->is_active())
            return; // armed at it by an earlier drain -- the first of this call, a pass before --, nor fired since
        const auto now = std::chrono::steady_clock::now();
        if (deadline <= now && _timer_failures > 0) [[unlikely]] {
            arm_in_a_streak(deadline);
            return;
        }
        _armed_for = deadline;
        _timer_event->start(qb::detail::to_ev_seconds(deadline <= now ? qb::duration::zero() : qb::duration{deadline - now}));
    }
    QB_NOINLINE QB_COLD void
    arm_in_a_streak(std::chrono::steady_clock::time_point deadline) noexcept {
        arm_at(deadline, std::nullopt);
    }

    /// From the `catch (...)` of an arm_timer() a drain makes: the backend's deadline could not be read (its
    /// next_timeout() threw). Said, and the timer armed as for a deadline due now, by arm_timer()'s rules: at once with
    /// no failed pass -- no later than any retry that drain wanted --, else at the instant a failing streak set: a
    /// backoff from now, which every read pushed back, starved the timer's pass. That pass reads the
    /// deadline again, and backs off while it still fails. Left unarmed, an idle connection served no PTO and no idle
    /// timeout until traffic came (Huly QB-1283).
    QB_NOINLINE QB_COLD void
    rearm_after_unread_deadline() noexcept {
        qb::io::async::detail::log_handler_exception("a QUIC backend's next_timeout()", "its timer armed to read it again");
        if (_backend && _timer_event)
            arm_at(std::chrono::steady_clock::now(), std::nullopt);
    }

    /// An event drain an exception left: one more failure of its streak, and the timer armed to make it again -- an open
    /// endpoint's by arm_timer()'s rules, a closed one's by `retry_once_closed()`.
    QB_NOINLINE QB_COLD void
    an_event_drain_failed() noexcept {
        if (_event_drain_failures < std::numeric_limits<std::uint32_t>::max())
            ++_event_drain_failures;
        if (!_socket.is_open()) {
            retry_once_closed();
            return;
        }
        try {
            arm_timer();
        } catch (...) {
            rearm_after_unread_deadline(); // its deadline could not be read
        }
    }

    /// The timer of a closed endpoint whose drain of events failed, armed to make that drain again (Huly QB-1284): at the
    /// streak's backoff alone -- no deadline of the backend's is served there, and one in the past, or unread, ran the
    /// retry at every pass while it failed. On the live loop of the calling thread alone: an endpoint with static storage
    /// is closed after its thread's, one that outlives its thread by another, and a timer started then writes into the
    /// freed loop (Huly QB-1246).
    QB_NOINLINE QB_COLD void
    retry_once_closed() noexcept {
        if (!_backend || !_timer_event || static_cast<struct ev_loop *>(_timer_event->loop) != qb::io::async::detail::thread_loop().raw)
            return;
        start_timer(backoff(_event_drain_failures - 1));
    }

protected:
    void
    fail_transport(std::uint64_t error_code, std::string_view reason, qb::io::quic::close_code_space space = {}) { // space: none
        // A class's own failure from a read's handler: the read's packets first -- the endpoint's own come from a
        // socket that failed, under the drain that took them --, before it reads whether it failed already: a write
        // the socket refuses there is that failure, told as before.
        let_go(its_socket::failed);
        its_generation_ended();
        const bool failed_before = std::exchange(_transport_failed, true); // it fails once, until a start succeeds
        end_the_row();                                                     // the batch being told, if any, reads it
        if (!failed_before)
            ++_transport_epoch;
        // Released, and nothing told again: a client whose close was told, a transport that failed before (QB-1284).
        if (std::exchange(_socket_close_told, false) || failed_before) [[unlikely]]
            return;
        const bool listener_told = _server_role && _listener_close_told;                    // the backend's listener close was told
        const auto before        = queue_a_failed_servers_peers(error_code, reason, space); // a server's peers first (QB-1284)
        _state                   = state::closed;
        _open                    = false;
        _connected_peers.clear();
        // Held, as every dispatch (Huly QB-1283): reached from the packet drain that leads every call, it
        // unwound before that call's event drain and reap, and nothing drained the events queued after the close.
        bool        ended = false; // the mark of this call
        marked_call call{*this, ended};
        if (!listener_told) {
            // Its own close follows what waits -- closes of the generation before, then its peers' --, told by whoever tells
            // them, as the endpoint's own -- superseded by a backend start that returns first (Huly QB-1283:
            // a connector that listened, then connected from a handler, heard its new connection's close first;
            // telling them here, nested under the handler, refused nothing, and a start from one of their handlers was
            // then told this close of the attempt before it). Always queued: every close is told under a drain (QB-1284),
            // the hooks after a drain run after it.
            bool queued = false;
            try {
                pending_close failed;
                failed.own        = true;
                failed.event.type = qb::io::quic::backend_event::kind::connection_closed;
                set_code(failed.event, error_code, space);
                failed.event.text              = std::string(reason);
                failed.event.connection_reason = qb::io::quic::disconnect_reason::transport_error;
                _pending_closes.push_back(std::move(failed));
                queued = true;
            } catch (...) {
                _pending_closes.erase(_pending_closes.begin() + static_cast<std::ptrdiff_t>(before), _pending_closes.end());
            }
            if (queued && _started_under_a_close != 0 && _closing_depth == 0) [[unlikely]] {
                // A start from a close's handler whose transport failed at once: its closes are told at a later pass,
                // by the timer armed now -- the call that told the close returns, and the loop runs in between.
                _deferred_closes += _pending_closes.size() - before;
                if (_timer_event)
                    start_timer(qb::duration::zero());
            }
            if (queued) {
                call.finish();
                tell_what_a_failed_transport_queued(); // under a drain: its hooks run after them (Huly QB-1284)
                return;
            }
        }
        // Its own close's allocation failed: connection 0's close alone, told now -- the peers' just queued dropped, never
        // told after it. Or its listener's close was told: nothing of its own, the peers' closes told as above.
        if (!listener_told)
            dispatch_a_failed_transports_close(call.frame(), error_code, reason, space);
        call.finish();
        tell_what_a_failed_transport_queued();
    }

private:
    /// The backend's statistics, read for `stats()` when it is asked. A failed transport's backend never learnt of the
    /// failure: its connections are gone, and none is counted (Huly QB-1283).
    void
    sample_stats() const noexcept {
        _stats = _backend->current_stats();
        if (_transport_failed) [[unlikely]] {
            _stats.active_connections = 0;
            _stats.active_streams     = 0;
        }
    }

protected:
    void
    flush_udp_packets() {
        if (!_socket.is_open()) [[unlikely]] {
            // Its transport failed, or the endpoint closed: nothing can be sent. A write on the closed socket failed
            // the transport again and told its close again: what is pending is dropped.
            _pending_udp_packets.clear();
            return;
        }
        std::uint64_t budget = _settings.udp_tx_batch_size ? _settings.udp_tx_batch_size : std::numeric_limits<std::uint64_t>::max();
        while (!_pending_udp_packets.empty() && budget-- > 0) {
            auto const &pkt = _pending_udp_packets.front();
            if (!pkt.remote) {
                _pending_udp_packets.pop_front();
                continue;
            }
            const auto ret = _socket.write(pkt.payload.data(), pkt.payload.size(), pkt.remote);
            if (ret < 0) {
                const int error = qb::io::socket::get_last_errno();
                if (qb::io::socket::not_send_error(error))
                    break; // transient (EWOULDBLOCK/EAGAIN/EINTR/ENOBUFS) — retry on the next writable event
                if (_server_role) {
                    // A server multiplexes many connections on ONE UDP socket: a
                    // per-datagram / per-peer send error (EHOSTUNREACH, ECONNREFUSED,
                    // EMSGSIZE, …) must drop only THIS datagram — never tear down the
                    // whole listener and every other connection. fail_transport closes
                    // the socket and reports connection_closed{0} (= listener closed),
                    // so calling it here let one unreachable peer kill the entire server.
                    _pending_udp_packets.pop_front();
                    continue;
                }
                if (_socket_close_told) [[unlikely]] {
                    // A client whose close was told -- what its close left, flushed by a later drain: the credit drain
                    // under close(), a writable event or a retry after a close its backend reported --: what the system
                    // refuses is dropped as the close's last write drops it (`write_what_the_close_left()`), never a
                    // failure of a transport whose close was told -- it told that close a second time (Huly
                    // QB-1283).
                    if (a_datagrams_own_send_error(error)) {
                        _pending_udp_packets.pop_front();
                        continue;
                    }
                    _pending_udp_packets.clear();
                    return;
                }
                fail_its_socket(static_cast<std::uint64_t>(error), "QUIC UDP write failed");
                return;
            }
            _pending_udp_packets.pop_front();
        }
    }

private:
    /// The packet drain's guard: at its end, however the drain ends, the streak of its failures and the credit it took
    /// over are settled -- once the mark of the frame it runs under is read (Huly QB-1284). A drain that completed
    /// ends its streak, in line; one an exception left is settled out of line (`a_packet_drain_failed()`).
    struct packet_drain_guard {
        endpoint                       &owner;
        const detail::endpoint_own_mark frame; // the draining function's: its mark read first at the guard's end
        qb::io::quic::backend          *attached;
        const bool                      pending;           // the credit it took over: a drain that fails keeps it
        bool                            completed = false; // set by each return of the drain: unset, the drain threw
        QB_GNU_ALWAYS_INLINE ~packet_drain_guard() noexcept {
            frame.returned(); // the endpoint destroyed under the handlers its packets ran: refused before it is read
            if (owner._backend.get() != attached)
                return;
            if (completed) [[likely]]
                owner._packet_drain_failures = 0;
            else
                owner.a_packet_drain_failed(pending);
        }
    };

    /// A packet drain an exception left, on the backend it began on: one more failure of its streak.
    QB_NOINLINE QB_COLD void
    a_packet_drain_failed(const bool pending) noexcept {
        const bool first_failure = _packet_drain_failures == 0;
        if (_packet_drain_failures < std::numeric_limits<std::uint32_t>::max())
            ++_packet_drain_failures;
        // A drain an exception left keeps the credit it took over: this is still the backend that received it.
        if (pending)
            _credit_packets_pending = true;
        // And its timer armed all the same: unarmed, a start whose first flush threw never sent its Initial, a
        // connection whose timeout's flush threw had no idle timeout (Huly QB-1283). What it queued before the failure
        // leaves at the next writable event, and so do what the backend still wants to write and a credit it owes, at
        // the first failure of a streak; a failure that follows one takes the writable event back, unless datagrams
        // wait, and leaves the retry to the timer, armed no later than the streak's backoff while anything is due
        // (Huly QB-1283). Its drain carries the credit: asked of the writable event, a lasting failure spun.
        if (!_socket.is_open())
            return;
        const bool datagrams = !_pending_udp_packets.empty();
        const bool owed      = _credit_packets_pending || _backend->wants_write();
        if (_io_event) {
            const bool write = datagrams || (first_failure && owed);
            if (write && !(_io_event->events & EV_WRITE))
                _io_event->set(_io_event->events | EV_WRITE);
            else if (!write && !first_failure && (_io_event->events & EV_WRITE))
                _io_event->set(_io_event->events & ~EV_WRITE);
        }
        try {
            if ((datagrams || owed) && !first_failure)
                arm_timer(packet_drain_retry());
            else
                arm_timer();
        } catch (...) {
            rearm_after_unread_deadline(); // its deadline could not be read
        }
    }

    /// `drain_backend_packets()`, under the frame of the function that drains.
    void
    drain_packets_under(const detail::endpoint_own_mark frame) {
        if (!_backend)
            return;
        packet_drain_guard credit_guard{*this, frame, _backend.get(), _credit_packets_pending};
        // Any ordinary send/close drain also flushes credits queued by the current handler.
        // Consume before calling out: a synchronous transport failure may enqueue new credit.
        _credit_packets_pending = false;
        // Nothing waits to be written: nothing to flush, no failure of the transport under it, no handler that could
        // have taken the backend away -- a drain that found no packet goes straight on, and reads the queue no more:
        // nothing below adds to it. Each way asks the watcher for itself (`watch_the_socket()`): with one answer
        // carried over the two, a drain that found nothing tested once more, past the socket, whether it had.
        bool open;
        if (_pending_udp_packets.take(*_backend)) {
            flush_udp_packets();
            if (!_backend) {
                credit_guard.completed = true; // every return sets it; unread here: the backend is not the one attached
                return;
            }
            open = watch_the_socket(!_pending_udp_packets.empty());
        } else {
            open = watch_the_socket(false);
        }
        if (!open) {
            // The flush failed the transport, or a handler under it closed the endpoint (a close() from the close's own
            // handler): its watchers stay stopped and its timer unarmed, and nothing is left to credit. Re-armed, the
            // backend's next timeout -- a PTO probe -- wrote on the closed socket, failed the transport again and told
            // its close again, at every PTO until the handshake's or the idle timeout (Huly QB-1283).
            credit_guard.completed = true;
            return;
        }
        arm_after_a_drain(*_backend);
        credit_guard.completed = true;
    }

    /// What a packet drain asks of the socket's watcher once its datagrams are written, or none was found: the writable
    /// event while datagrams wait or the backend wants to write, the readable one alone otherwise. False, and nothing
    /// asked: the socket is closed.
    QB_GNU_ALWAYS_INLINE bool
    watch_the_socket(const bool datagrams_wait) {
        if (!_socket.is_open())
            return false;
        if (datagrams_wait || _backend->wants_write()) {
            if (_io_event)
                _io_event->set(_io_event->events | EV_WRITE);
        } else if (_io_event && (_io_event->events & (EV_READ | EV_WRITE)) != EV_READ) { // else it asks for that already
            _io_event->set(EV_READ);
        }
        return true;
    }

protected:
    void
    drain_backend_packets() {
        own_frame frame{*this}; // a start's first flush, a class's own call: a frame of their own
        drain_packets_under(frame.frame);
    }

private:
    /// The event drain's guard. RAII, not a bare `_draining_events = false` at the bottom: an exception escaping the
    /// credit drain's packet generation (a plain `std::bad_alloc`) would strand `_draining_events == true` for ever,
    /// every later call bailing out at the drain's first test -- the socket read, no event ever delivered again, on a
    /// server for every connection. Mirrors the guards in `listener::_drain_deferred` and
    /// `CoroutineScheduler::run_ready`. At its end the mark of the frame it runs under is read first (Huly QB-1284).
    struct event_drain_guard {
        endpoint                       &owner;
        const detail::endpoint_own_mark frame; // the draining function's: its mark read first at the guard's end
        event_drain_guard(endpoint &ep, const detail::endpoint_own_mark under) noexcept
            : owner(ep)
            , frame(under) {
            ++owner._drain_depth;
        }
        event_drain_guard(event_drain_guard const &)            = delete;
        event_drain_guard &operator=(event_drain_guard const &) = delete;
        QB_GNU_ALWAYS_INLINE ~event_drain_guard() noexcept {
            frame.returned(); // the endpoint destroyed under the handlers the drain ran: refused before it is read
            --owner._drain_depth;
            owner._draining_events = false;
            if (owner._credit_packets_pending) [[unlikely]]
                owner.a_credit_outlived_its_drain();
        }
    };

    /// An event drain ended with a credit still owed: an exception can bypass the final credit flush. Arrange one
    /// writable retry without changing the watcher at all on a normally completed read -- unless the packet drain is
    /// failing: its guard decided, the timer retries (Huly QB-1283).
    QB_NOINLINE QB_COLD void
    a_credit_outlived_its_drain() noexcept {
        if (_packet_drain_failures == 0 && _io_event && _socket.is_open() && !(_io_event->events & EV_WRITE))
            _io_event->set(_io_event->events | EV_WRITE);
    }

    /// `drain_backend_events()`, under the frame of the function that drains. Each pass that tells something -- kept
    /// closes, a batch -- is followed by ONE packet drain, whether or not a handler sent: what the handlers left the
    /// backend to write -- an acknowledgement due by then, a credit -- leaves once they have all run. The events are
    /// then drained once more -- what the writing queued is told before the hooks --, and after that a pass repeats
    /// only when a handler or a credit asked, as before: a backend that never runs dry is told one batch more in the
    /// call, and the call returns. Packets still owed when it begins (`_credit_packets_pending`: a credit, or a
    /// read's own -- `handle_io()` drains none before its events) are drained after its first pass, told or not, and
    /// ask for the events again as a credit's do. Not under close(), which writes what it left itself: a backend a
    /// close's handler put in place holds nothing of the socket being closed.
    void
    drain_events_under(const detail::endpoint_own_mark frame) {
        if (!_backend && !closes_pending() && !_peers_close_owed)
            return;
        // Non-reentrant event dispatch. A user handler reached from a dispatch() below may
        // synchronously call send_stream_data() / extend_stream_credit() / reset_stream(), each of
        // which re-enters this function. Dispatching the freshly-queued events on that nested stack
        // is the root of a whole class of UAF / buffer-underflow bugs: the reentrant event (a
        // connection_closed / stream_closed / RST) frees the very connection, session or stream
        // output buffer the outer caller is still operating on. Defer instead — a reentrant call
        // only flags a re-drain, and the outermost loop dispatches the queued events after the
        // current handler has fully unwound and its objects are stable again.
        if (_draining_events) {
            _drain_events_again = true;
            return;
        }
        event_drain_guard drain_guard{*this, frame}; // not const: g++ keeps in memory a const object a constructor wrote
        // What an event's handler throws -- the derived class's `on(...)`; a stream session's own handlers are
        // contained before (Huly QB-1283) -- is held (`hold()`), and the drain goes on: every event of the batch is
        // delivered and the reap below runs. Unwound at once, it dropped every event after it (a stream or a connection
        // closed never told) and skipped the reap. So is what the backend's own drain_events() throws (the reap still
        // runs), what the credit drain throws, and what the reap throws; the outermost call lets the first go on once
        // it is done (`call_scope`).
        bool packets_failed = false;
        bool left_to_outer  = false;
        bool once_more      = true; // the one pass a packet drain made for what a pass told may ask for
        for (;;) {
            _draining_events = true;
            do {
                _drain_events_again = false;
                // What a start after a close kept of the generation before: first, told by the outermost
                // drain. A drain run from the reap or `drained` of a drain on the stack stops where closes wait, whole
                // -- nothing more dispatched, no hook run -- and leaves them, and what follows them, to that drain,
                // which passes again after its hooks: run on, it told them under the hook (Huly QB-1283; so did
                // a drain begun there with nothing waiting, whose handler then started again).
                bool told = false; // this pass told something: kept closes, a batch
                if (closes_pending()) {
                    if (_drain_depth > 1) {
                        left_to_outer = true;
                        break;
                    }
                    tell_pending_closes_under(frame);
                    told = true;
                    if (!_backend)
                        break; // a start that threw dropped it: the reap below still runs
                }
                // A backend is in place: every pass begins with one, or with closes left to tell -- the drain's first
                // test, the loop's own and the test after the hooks say so --, and only a handler takes it away.
                try {
                    if (_event_drain_failures != 0) [[unlikely]] {
                        told |= tell_after_a_failed_drain(frame); // a kept batch first; the streak ends as it returns
                    } else {
                        fetched<qb::io::quic::backend_event> batch{_backend->drain_events()};
                        if (!batch.all.empty()) {
                            told = true;
                            tell_batch(frame, batch.all, 0);
                        }
                    }
                } catch (...) {
                    hold("a QUIC endpoint's event drain or peer registration");
                    an_event_drain_failed(); // what it gave back is drained again no later than a backoff
                    // The packets a read owes are still drained, out of line: the pass ends there. A batch kept is a
                    // batch this pass was telling: what its handlers left the backend to write leaves too.
                    drain_packets_after_a_failed_event_drain(frame, told || !_batch.empty(), packets_failed);
                    break;
                }
                // ONE packet drain after what this pass told, whether or not a handler sent; the packets owed -- a
                // read's own, a credit's --, as before. Then the events again: writing can itself queue a close, told
                // under this same guard, before the outermost reap. Owed packets ask for them at each of their drains,
                // as a credit's always did; a drain made for what a pass told alone asks once in a call -- asking at
                // each, a backend that had events at every drain kept the call from ever returning.
                if (((told && _closing_depth == 0) || _credit_packets_pending) && _backend && !packets_failed) {
                    const bool owed = _credit_packets_pending; // read before the drain takes it
                    try {
                        drain_packets_under(frame);
                    } catch (...) {
                        // Its guard kept the obligation: a writable event retries it while the socket is open (a failed
                        // transport has nothing left to credit). Never again in this drain, which would spin on a
                        // failure that persists (an allocation) -- but what the batch's handlers queued is still
                        // delivered below (Huly QB-1283: a `break` left it for a drain that may never come).
                        hold("a QUIC endpoint's packet drain after its events");
                        packets_failed = true;
                    }
                    if (owed || std::exchange(once_more, false))
                        _drain_events_again = true;
                }
            } while (_drain_events_again && (_backend || closes_pending() || _peers_close_owed));
            _draining_events = false; // clear BEFORE the reap below (the guard's dtor is a harmless re-clear)
            if (left_to_outer)
                break; // the outer drain passes again after its hooks: closes wait
            // Reap / stats run once, at the outermost drain, after every event has been dispatched and
            // no reentrant re-drain remains pending — so after_dispatch_events() (the HTTP/3 connection
            // reap) never frees a connection while a dispatch is still on the stack. It performs no
            // sends, so running it with the guard cleared cannot re-enter a nested dispatch.
            try { // also after a drain whose backend a start that threw dropped (Huly QB-1283)
                tell_after_dispatch_events(frame);
            } catch (...) {
                hold("a QUIC endpoint's reap (after_dispatch_events())");
            }
            if (_backend) {
                try {
                    tell(frame, event::drained{});
                } catch (...) {
                    hold("a QUIC endpoint's dispatch(event::drained)");
                }
            }
            // A start from the reap or `drained` kept closes of the generation before: told by another pass, once
            // those hooks returned -- never under them (Huly QB-1283).
            if (!closes_pending())
                break;
        }
    }

    /// What a pass tells after an event drain that failed (`_event_drain_failures`), out of line: the closes a
    /// set_backend() could not take out, else the batch a failed peer registration kept, from the event that failed --
    /// nothing is asked of the backend before it is told --, else the backend's events as any pass tells them. The
    /// streak ends as it returns, unless a handler it told left closes owed (set_backend()), which begin one; an
    /// ordinary pass reads the streak and writes nothing. Returns whether it told anything.
    QB_NOINLINE QB_COLD bool
    tell_after_a_failed_drain(const detail::endpoint_own_mark frame) {
        bool told = false;
        if (_peers_close_owed) {
            tell_the_peers_closes(frame);
            told = true;
        } else if (!_batch.empty()) {
            tell_batch(frame, _batch, _batch_at);
            _batch.clear();
            told = true;
        } else {
            auto batch = _backend->drain_events();
            if (!batch.empty()) {
                tell_batch(frame, batch, 0);
                told = true;
            }
        }
        _event_drain_failures = _peers_close_owed ? 1 : 0; // owed: a handler just told replaced the backend
        return told;
    }

    /// The pass's packet drain after the backend's drain of events failed (`drain_events_under()`), out of line: the
    /// same packet drain as after a pass that told, which asks for the events no more -- the pass ends --, so the one
    /// pass more a call's told passes may ask for (`once_more`) is left to a later pass of the call that tells.
    QB_NOINLINE QB_COLD void
    drain_packets_after_a_failed_event_drain(const detail::endpoint_own_mark frame, bool told, bool &packets_failed) noexcept {
        if (((told && _closing_depth == 0) || _credit_packets_pending) && _backend && !packets_failed) {
            try {
                drain_packets_under(frame);
            } catch (...) {
                hold("a QUIC endpoint's packet drain after its events");
                packets_failed = true;
            }
        }
    }

protected:
    /// The event drain where no call hands it its frame -- one a derived class runs itself, a start's, a failed
    /// transport's --: a call too. What it holds goes on from its end, unless a call of the endpoint is open under it
    /// (Huly QB-1283). A public call drains under its own scope, and opens no other.
    void
    drain_backend_events() {
        bool        ended = false; // the mark of this call
        marked_call call{*this, ended};
        drain_events_under(call.frame());
        call.finish();
    }

private:
    /// The two drains a call ends with: the packets, then the events. What the packet drain throws -- an allocation
    /// building a packet -- is held, and the event drain still runs: unwound from there, the events the call produced
    /// waited for the next call, and a close() -- whose watchers stop after it -- left its closes in the backend for
    /// good (Huly QB-1283). Returns whether the packet drain completed.
    bool
    drain_backend() {
        bool packets_drained = true;
        try {
            drain_backend_packets();
        } catch (...) {
            hold("a QUIC endpoint's packet drain");
            packets_drained = false;
        }
        drain_backend_events(); // a call of its own, where none is open
        return packets_drained;
    }

    /**
     * @brief What a read left its backend to write, written before anything takes that backend away from it -- and
     *        before the `connected` the read completes is told (Huly QB-1284).
     * @details A read tells its events before it writes its packets (`handle_io()`): until the packet drain after the
     *          batch, the backend holds what the read owes -- its acknowledgements, a handshake's last flight, the
     *          CONNECTION_CLOSE a fatal read queued -- while the program runs. They are written:
     *          - by `let_go()`, the only function that closes the socket or takes the backend away, before it does: the
     *            peer of a client whose read failed fatally, and that started again from the close's handler, learnt of
     *            the end by its handshake timeout; a `close()` from a read's handler over a backend `set_backend()`
     *            handed over closed the socket with the read's packets in the backend;
     *          - before the backend's own close, in `close()` and `close_connection()`: its CONNECTION_CLOSE ends what
     *            the library writes, and a client closed from its `connected` never sent its handshake's last flight;
     *          - before a `connected` a read completes is told, in both roles: what the library gives of the read's
     *            packets -- the handshake's last flight unless its pacer holds it for a later pass, as in 3.3.0.
     *          The destructor closes first (`close()`).
     *          A credit owed under a dispatch outside a read is its batch's, or the close's own drain's, as in 3.3.0.
     *          What the drain throws is held, as a call's -- logged where no call is open (`set_backend()`).
     */
    /// What becomes of the socket when the endpoint lets go (`let_go()`).
    enum class its_socket : std::uint8_t {
        kept,        ///< as it is: the backend alone goes
        handed_over, ///< what a told close left on it written once, its told rules ended: it serves the next backend
        closed,      ///< its watchers stopped, what a close left on it written once, closed
        failed       ///< what was queued on it dropped, its watchers stopped, closed: a failed transport writes no more
    };

    /**
     * @brief The only function of the endpoint that closes its socket or takes its backend away (Huly QB-1284): what a
     *        read left the backend to write is written first, while both are in place.
     * @details `end_close()` (every `close()`), `release_closed_transport()`, `restart_after_close()` (a `connect()` or
     *          `listen()` on a closed endpoint), `set_backend()`, `fail_transport()` and the two starts that throw
     *          close the socket or replace the backend through it, and nothing else does. The socket is then `kept`,
     *          `handed_over`, `closed` or closed as a `failed` transport's (`its_socket`), and the backend is exchanged
     *          with `*next` when one is given -- an empty one removes it --: the caller holds the old one from there.
     */
    QB_NOINLINE QB_COLD void
    let_go(its_socket socket, std::unique_ptr<qb::io::quic::backend> *next = nullptr) noexcept {
        write_what_the_backend_owes();
        switch (socket) {
            case its_socket::kept:
                break;
            case its_socket::handed_over:
                write_what_the_close_left();
                _socket_close_told = false;
                break;
            case its_socket::closed:
                if (_io_event)
                    _io_event->stop();
                if (_timer_event)
                    _timer_event->stop();
                write_what_the_close_left();
                if (_socket.is_open())
                    _socket.close();
                _socket_close_told = false;
                break;
            case its_socket::failed:
                _pending_udp_packets.clear();
                if (_io_event)
                    _io_event->stop();
                if (_timer_event)
                    _timer_event->stop();
                if (_socket.is_open())
                    _socket.close();
                break;
        }
        if (next) {
            _credit_packets_pending = false;
            _backend.swap(*next);
        }
    }

    QB_GNU_ALWAYS_INLINE void
    write_what_the_backend_owes() noexcept {
        if (!_read_packets_owed || !_credit_packets_pending || !_backend) [[likely]]
            return;
        write_what_a_read_owes();
    }

    /// `write_what_the_backend_owes()`'s drain, out of line: the paths it serves are rare -- a `connected`, a close, a
    /// start or a replacement under a read's handler --, and in line at each it grew the calls that read and send.
    QB_NOINLINE QB_COLD void
    write_what_a_read_owes() noexcept {
        try {
            own_frame frame{*this};
            drain_packets_under(frame.frame);
        } catch (...) {
            hold("a QUIC endpoint's packet drain of what a read owes");
        }
    }

    /// `drain_backend()` for a call of the endpoint, under that call's scope and frame: no scope of its own.
    bool
    drain_under(const detail::endpoint_own_mark frame) {
        bool packets_drained = true;
        try {
            drain_packets_under(frame);
        } catch (...) {
            hold("a QUIC endpoint's packet drain");
            packets_drained = false;
        }
        drain_events_under(frame);
        return packets_drained;
    }

    /// A handler can start another generation. The drain then ends this batch, including any interrupted prefix.
    /// Keep a handler's exception and continue. If registering a peer fails, no handler has run for that event:
    /// retry it and its suffix before fetching any more events. The drain arms its usual retry on the way out.
    /// During close(), an unlisted peer cannot be retried after the backend ends: omit its connected event, and every
    /// other event of that peer, so the already-announced peers' closes and the listener's close can still be told.
    /// Out of line, and held there: in line in the drain, a pass that told nothing ran the whole destructor of the batch
    /// it did not get, and g++ put it in line or not from one edit of this file to the next.
    QB_NOINLINE void
    tell_batch(const detail::endpoint_own_mark frame, std::vector<qb::io::quic::backend_event> &batch, std::size_t at) {
        const auto  epoch = _transport_epoch;
        auto *const first = batch.data(); // no handler adds to a batch: its events and their end are read once
        auto *const end   = first + batch.size();
        telling     row{&batch, first + at, end};
        // A batch that begins on a closed endpoint -- a failed transport closed it -- tells no event in a row, unless the program
        // gave it since a backend that it started: all that this one says is told, as in 3.3.0 (Huly QB-1389).
        if (_state == state::closed && !serves_past_its_close()) [[unlikely]]
            row.until = first;
        bool peer_not_listed = false; // set where a listing's failure is caught (tell_event())
        _telling             = &row;
        for (auto *event = first + at;; ++event) {
            if (event >= row.until) [[unlikely]] {
                // The batch's end, or what its rest must read happened under a handler -- the endpoint destroyed among
                // it: the frame's mark first, before anything of the endpoint is read.
                frame.returned();
                if (event == end || _transport_epoch != epoch)
                    break;
                if (!told_after_an_end(*event))
                    continue;
            }
            row.at = event; // before its handler: a start inside it takes the closes it keeps from the events after it
            try {
                tell_event(frame, *event, event->text, peer_not_listed);
            } catch (...) {
                // This catch reads its frame's mark itself, first, where the endpoint's other catches read none: there
                // the handler ran under `programs_code`, which reads the mark as the handler returns or throws; the
                // kinds told last run without it (tell_last(): the mark is read once a row, not once an event). So a
                // handler that destroyed the endpoint and then threw is refused here, before anything of the endpoint
                // is read -- without this line, what it threw was held in freed memory.
                frame.returned();
                if (std::exchange(peer_not_listed, false)) {
                    // A close cannot retry a peer it never announced: its backend has already
                    // queued the closes of the announced peers. Drop this connected event and
                    // carry on to those closes, as the pre-retained-batch close did -- and what
                    // else is that peer's: the rest of the batch reads whose it is (told_after_an_end()).
                    if (_closing_depth != 0) {
                        row.until = first;
                        continue;
                    }
                    keep_for_a_retry(row);
                    throw;
                }
                hold("a QUIC endpoint's event handler");
            }
        }
        _telling = nullptr;
    }

    /// The batch being told is kept for the next drain, to be told again from the event whose peer could not be listed
    /// -- no handler ran for it -- and the events after it. Out of line, and reading the row alone: the loop keeps
    /// nothing in its frame for a path no batch takes.
    QB_NOINLINE QB_COLD void
    keep_for_a_retry(telling const &row) {
        _batch_at = static_cast<std::size_t>(row.at - row.batch->data());
        if (row.batch != &_batch)
            _batch = std::move(*row.batch);
        _telling = nullptr;
    }

    /// What the rest of the batch being told must read happened: none of its events is told in a row any more.
    void
    end_the_row() noexcept {
        if (_telling)
            _telling->until = _telling->batch->data();
    }

    /// Whether an event is told after an end: a failed transport told its close (fail_transport()), and what the backend
    /// reports after it is of a connection that is gone -- its close again, the rest of a batch's data, which admitted a
    /// session mid-stream on the dead connection --: dropped. A server whose listener closed, or an endpoint whose own
    /// close() ran: what its batch still carries after that close is of the connections that ended with it -- each one's
    /// close is told, and nothing else (Huly QB-1283). A client's too: its close() from a handler left the rest of the
    /// batch -- the closed connection's data, a `connected` -- told after it. A server still open is closing, and could
    /// not list a peer: what is of a peer it never told `connected` is not told (Huly QB-1284).
    [[nodiscard]] bool
    told_after_an_end(qb::io::quic::backend_event const &event) const noexcept {
        using kind = qb::io::quic::backend_event::kind;
        if (_transport_failed)
            return false;
        if (_state == state::closed)
            return event.type == kind::connection_closed;
        return !_server_role || event.connection_id == 0 || event.type == kind::connected || is_connected_peer(event.connection_id);
    }

    /// An event told, its filters read (`told_after_an_end()`): its kind's case, one jump.
    QB_GNU_ALWAYS_INLINE void
    tell_event(const detail::endpoint_own_mark frame, qb::io::quic::backend_event const &event, std::string &text, bool &peer_not_listed) {
        using kind = qb::io::quic::backend_event::kind;
        switch (event.type) {
            case kind::connected: {
                // A read that completes a handshake writes what the library gives before `connected` is told -- its
                // last flight, unless the pacer holds it for a later pass, as in 3.3.0: one datagram more a connection.
                if (_read_packets_owed) {
                    const auto epoch = _transport_epoch;
                    write_what_the_backend_owes();
                    if (_transport_epoch != epoch) [[unlikely]]
                        return; // that write failed the transport: its close is told, not this connection's start
                }
                if (_server_role && event.connection_id != 0) {
                    try {
                        list_connected_peer(event.connection_id);
                    } catch (...) {
                        peer_not_listed = true; // no handler ran for the event: the batch keeps it (tell_batch())
                        throw;
                    }
                }
                _state = state::connected;
                tell_last(qb::io::async::quic::event::connected{event.connection_id, std::move(text)});
                return;
            }
            case kind::connection_closed: {
                if (!_server_role || event.connection_id == 0) {
                    _state = state::closed;
                    _open  = false;
                    end_the_row(); // the rest of the batch: its closes alone, or nothing (the epoch moves)
                    if (!_server_role) {
                        _connected_peers.clear();
                        ++_transport_epoch; // the rest of the batch is of the connection that closed
                        _client_close_told = true;
                        _socket_close_told = true;
                    } else {
                        // a server keeps its connected peers -- each one's close follows its listener's in the batch --,
                        // and what its listener's close was: a close made for a connection carries it
                        _listener_close_reason = event.connection_reason;
                        _listener_close_told   = true; // told below, in this dispatch
                        keep_the_listeners_close_code(event);
                    }
                } else {
                    const bool told_connected = forget_connected_peer(event.connection_id);
                    if (_state == state::closed) { // a server whose listener closed stays closed
                        if (!told_connected && !serves_past_its_close()) [[unlikely]]
                            return; // nor told the close of a connection it was never told connected
                    } else {
                        _state = _backend->current_stats().active_connections > 0 ? state::connected : state::listening;
                        _open  = true;
                    }
                }
                tell_a_reported_close(frame, qb::io::async::quic::event::connection_closed{
                                                 event.connection_id,
                                                 event.connection_reason == qb::io::quic::disconnect_reason::none
                                                     ? qb::io::quic::disconnect_reason::transport_error
                                                     : event.connection_reason,
                                                 event.error_code, std::move(text), event.code_space
                                             });
                return;
            }
            case kind::stream_started:
                tell_last(qb::io::async::quic::event::stream_started{
                    event.connection_id, event.stream_id, stream_direction(event.stream_id), stream_origin(event.stream_id)
                });
                return;
            case kind::stream_data:
                tell_last(
                    qb::io::async::quic::event::stream_data{event.connection_id, event.stream_id, payload_of(event), event.error_code != 0});
                return;
            case kind::stream_data_acked:
                tell_last(qb::io::async::quic::event::stream_data_acked{event.connection_id, event.stream_id, event.error_code});
                return;
            case kind::stream_closed:
                tell_last(qb::io::async::quic::event::stream_closed{
                    event.connection_id, event.stream_id,
                    event.stream_reason == qb::io::quic::stream_close_reason::none ? qb::io::quic::stream_close_reason::reset
                                                                                   : event.stream_reason,
                    event.error_code, event.one_half
                });
                return;
            case kind::datagram:
                tell_last(qb::io::async::quic::event::datagram{event.connection_id, payload_of(event)});
                return;
            case kind::stream_limit_raised:
                tell_last(qb::io::async::quic::event::stream_limit_raised{event.connection_id, event.direction, event.error_code});
                return;
            case kind::peer_stop_sending:
                tell_last(qb::io::async::quic::event::peer_stop_sending{event.connection_id, event.stream_id, event.error_code});
                return;
        }
    }

public:
    endpoint() = default;
    explicit endpoint(qb::io::quic::settings settings)
        : _settings(settings) {}
    explicit endpoint(std::unique_ptr<qb::io::quic::backend> backend, qb::io::quic::settings settings = {})
        : _settings(settings)
        , _backend(std::move(backend)) {}

    endpoint(endpoint const &)            = delete;
    endpoint &operator=(endpoint const &) = delete;
    endpoint(endpoint &&)                 = delete;
    endpoint &operator=(endpoint &&)      = delete;
    /// Destroyed from outside its own frames. Destroyed under one, that frame stops the process -- one line, then
    /// std::terminate() -- when control returns to it; a frame that never returns (`std::exit()`) stops nothing (QB-1284).
    virtual ~endpoint() {
        close_as_it_is_destroyed(); // under a call's scope of its own: nothing leaves (Huly QB-1283)
        unregister_watchers();      // runs no code of the program
        // Last: the frames it is destroyed under are marked -- each stops the process as control returns to it
        // (handler_frame): every node the program built, and the one mark its own frames on the stack share.
        detail::endpoint_frame::end_every(_frames);
        if (_own_frames)
            *_own_frames = true;
    }

    [[nodiscard]] bool
    is_open() const noexcept {
        return _open;
    }
    [[nodiscard]] state
    current_state() const noexcept {
        return _state;
    }
    [[nodiscard]] qb::io::quic::settings const &
    settings() const noexcept {
        return _settings;
    }
    /// Moved by each end of what the connection ids name: the transport's failure, the close of a client's connection,
    /// a backend replaced or started again after its close (`set_backend()`, a `connect()` or `listen()` on a closed
    /// endpoint) -- never by a server's connections closing, whose ids are not reused. What an operation began on a
    /// connection is not carried on to the next one -- connection 0 may be another connection after a connect() from
    /// the close's handler (Huly QB-1283).
    [[nodiscard]] std::uint64_t
    transport_epoch() const noexcept {
        return _transport_epoch;
    }

    /// The backend's figures as they are at the call -- a failed transport's connections and streams counted as none --,
    /// or, with no backend in place, the last ones read. Read when asked, never copied by a drain (Huly QB-1284).
    [[nodiscard]] qb::io::quic::stats const &
    stats() const noexcept {
        if (_backend) [[likely]]
            sample_stats();
        return _stats;
    }
    /// Per-peer RTT estimate; id zero names a client's connection or a server's sole connected peer.
    [[nodiscard]] std::optional<qb::duration>
    smoothed_rtt(std::uint64_t connection_id = 0) const noexcept {
        return _backend ? _backend->smoothed_rtt(connection_for(connection_id)) : std::nullopt;
    }
    /// Refuse new handshakes on a live listener while preserving existing peers; false means unsupported.
    [[nodiscard]] bool
    set_accepting_connections(bool accepting) noexcept {
        return _backend && _backend->set_accepting_connections(accepting);
    }
    [[nodiscard]] qb::io::endpoint const &
    local_endpoint() const noexcept {
        return _local_endpoint;
    }
    [[nodiscard]] qb::io::quic::backend *
    backend() noexcept {
        return _backend.get();
    }
    [[nodiscard]] qb::io::quic::backend const *
    backend() const noexcept {
        return _backend.get();
    }

    /// Replaces the backend. On a live endpoint the connections and streams of the one before end with it, unannounced: no
    /// close is told -- `backend_replaced` is their end (`event::connection_closed` lists every end). The
    /// endpoint stands as it was, its state and its bound socket, and serves the backend put in place: one the program
    /// started is served, and closed with the endpoint; one not started serves nobody -- `listen()` answers false, `close()`
    /// tells nothing, a `close()` then a `listen()` start it. On a closed one -- `close()` first -- what the old backend still
    /// holds is taken out as a start after a close takes it out: a server's connections keep their close, told by the next
    /// drain or start (`restart_after_close()`); the endpoint's own close goes with the replacement (Huly QB-1283: a close()
    /// under a dispatch, then set_backend() from the same handler, destroyed its closes). A client whose close the backend
    /// reported and the endpoint told hands its socket over: what that close left on it is written once, a refusal dropped,
    /// and the socket serves the new backend as any transport -- its failure told as that backend's. What named the old
    /// connections is over: the epoch moves, and qb's facades clear their stream sessions and the streams they remember as
    /// ended (`backend_replaced`); an endpoint of one's own clears there what it built on them. The calls that address a
    /// connection -- a send, a credit, a reset, a stop, a DATAGRAM, an open, a connection's close, `close()`'s close of the
    /// backend -- reach the backend a start returned on, the endpoint's own or the program's, made before it gave the backend
    /// to the constructor or here, or since: the backend says it (`backend::started()`), and one that does not is reached, as
    /// in 3.3.0, until it refuses a start of the endpoint's. On one not started they do nothing, an open throws, and a flush
    /// of a session that has something to send, or a finish, answers false, its output kept. One given since the transport
    /// failed is not reached before the endpoint's next start (Huly QB-1389). Reads, timeouts and drains serve whatever
    /// backend is in place.
    void
    set_backend(std::unique_ptr<qb::io::quic::backend> backend) noexcept {
        const bool closed = _state == state::closed;
        // What the told close left on its socket written once, a refusal dropped, its told rules ended there: the
        // socket serves the backend put in place under the rules of any transport, its refused write or failed read
        // told as that backend's (kept, they silenced it; released, its deadlines went unserved: Huly QB-1283). On a
        // live endpoint what a read owes the old backend is that generation's last write, a refusal dropped -- never
        // a failure of the transport the new backend starts on, nor told: the old generation's end is not told
        // (hand_the_socket_on(), Huly QB-1284). From here `backend` holds the old one.
        closed ? let_go(_socket_close_told ? its_socket::handed_over : its_socket::kept, &backend) : hand_the_socket_on(backend);
        _backend_started = false; // the old one: at once, the flag never stands without a started backend in place
        _ask_the_backend = true;  // the program may have started the new one, or start it later (Huly QB-1389)
        if (closed) {
            try {
                take_out_previous_generation(backend.get());
            } catch (...) {
                // An allocation, or the old backend's own drain: noexcept, the replacement goes on. The peers stay
                // listed: each one's close is told from the list, which asks for no memory (tell_the_peers_closes()).
                _peers_close_owed = !_connected_peers.empty();
                qb::io::async::detail::log_handler_exception("a QUIC endpoint's take-out at set_backend()",
                                                             "the closes the old backend held are told with the listener's reason and code");
            }
            supersede_own_closes(); // the program replaced the backend itself: the endpoint's own close goes with it
            if ((_draining_events || _drain_depth > 0) && (_peers_close_owed || closes_pending()))
                _drain_events_again = true;
        }
        backend.reset(); // the old backend, gone before the hook below, as when it was replaced in place
        _native_backend_owned = false;
        if (!_peers_close_owed)
            _connected_peers.clear();
        replaced_backend(); // the event it tells runs under a frame of its own (Huly QB-1284)
    }

private:
    struct starting {
        bool &active;
        explicit starting(bool &flag) noexcept
            : active(flag) {
            active = true;
        }
        starting(starting const &)            = delete;
        starting &operator=(starting const &) = delete;
        ~starting() noexcept {
            active = false;
        }
    };

public:
    void
    set_settings(qb::io::quic::settings settings) noexcept {
        _settings = settings;
    }

    void
    poll() {
        bool        ended = false;      // the mark of this call
        marked_call call{*this, ended}; // what a dispatch under it throws goes on once both drains are done (Huly QB-1283)
        drain_under(call.frame());
        call.finish();
    }

    bool
    listen(qb::io::uri const &bind_uri, std::filesystem::path const &cert_file, std::filesystem::path const &key_file,
           std::vector<std::string> const &alpn_protocols = {std::string(qb::io::quic::alpn::h3)}) {
        if (_closing_depth > 0 || _starting) [[unlikely]]
            return false; // Retry after the enclosing close or start returns.
        // The call's own scope, first: what a handler told during the start throws goes on once the start is done,
        // never from its middle -- the owned backend not replaced, the socket not bound (Huly QB-1283).
        bool        ended = false; // the mark of this call
        marked_call call{*this, ended};
        bool        started = false;
        try {
            const starting guard{_starting};
            const bool     given = _ask_the_backend; // the backend in place is the program's to start: `start_on_a_socket()`
            if (!given)
                restart_after_close(); // a native backend whose creation throws: what the take-out kept is told all the same
            started = start_listening(given, bind_uri, cert_file, key_file, alpn_protocols);
        } catch (...) {
            tell_what_the_start_left();
            throw;
        }
        tell_what_the_start_left();
        call.finish();
        return started;
    }

    bool
    connect(qb::io::uri const &remote_uri, std::vector<std::string> const &alpn_protocols = {std::string(qb::io::quic::alpn::h3)}) {
        qb::io::quic::tls_config tls;
        tls.server_name.assign(remote_uri.host());
        return connect(remote_uri, tls, alpn_protocols);
    }

    /**
     * @brief Braced-ALPN overload: `connect(uri, {"h3", "hq-interop"})`.
     *
     * Load-bearing, not sugar. `qb::io::quic::tls_config` is an AGGREGATE whose first member is a
     * `std::filesystem::path`, so a braced list of string literals initialises it just as well as it
     * initialises `std::vector<std::string>` — which made the documented spelling
     * `connect(remote_uri, alpn_protocols = {"h3"})` (qb/readme/3_qb_io/quic_transport.md) an
     * AMBIGUOUS-overload compile error against the `tls_config` overload below. A braced-init-list
     * binds to `std::initializer_list` in preference to any other list-initialisation
     * ([over.ics.rank]/3.1), so this overload disambiguates without changing either signature, and
     * forwards straight through. `connect(uri)` (default ALPN) and `connect(uri, tls, {...})` are
     * unaffected — this overload is not viable for either arity.
     */
    bool
    connect(qb::io::uri const &remote_uri, std::initializer_list<std::string> alpn_protocols) {
        return connect(remote_uri, std::vector<std::string>(alpn_protocols));
    }

    bool
    connect(qb::io::uri const &remote_uri, qb::io::quic::tls_config tls,
            std::vector<std::string> const &alpn_protocols = {std::string(qb::io::quic::alpn::h3)}) {
        if (_closing_depth > 0 || _starting) [[unlikely]]
            return false; // Retry after the enclosing close or start returns.
        // The call's own scope, first: its first flush may fail the transport too.
        bool        ended = false; // the mark of this call
        marked_call call{*this, ended};
        bool        started = false;
        try {
            const starting guard{_starting};
            const bool     given = _ask_the_backend; // as in `listen()`
            if (!given)
                restart_after_close();
            started = start_connecting(given, remote_uri, std::move(tls), alpn_protocols);
        } catch (...) {
            tell_what_the_start_left();
            throw;
        }
        tell_what_the_start_left();
        call.finish();
        return started;
    }

    /// Opens a stream on the connection (id zero: a client's, or a server's sole connected peer). The stream limit is
    /// cumulative, raised by MAX_STREAMS (RFC 9000 section 4.6): read `bidirectional_streams_left()` first, wait for
    /// `event::stream_limit_raised` at 0; past it the open throws ("... failed with -206"). A client's id is 0 or its
    /// connection's own -- the backend's rule: the endpoint checks a server's ids only and hands a client's to its
    /// backend, which qb's native backend refuses when it names another connection; a backend of one's own checks it
    /// itself --; a server's peer told `connected` and not yet told its close -- closing, draining, its close listed --
    /// takes it, inert (the readers 0 / 0, a reset or a stop tells no `stream_closed`); any other id -- a close told or
    /// being told, never told `connected` --: unknown connection, or what the backend says of it when the program started
    /// that backend, which knows the peers it connected before. What is sent on an inert stream is never written:
    /// dropped at once on a connection this side is closing; queued on one its peer closed (draining), up to the
    /// pending bounds (`settings::max_pending_stream_bytes`, `max_pending_stream_frames`) -- a server's until the drain
    /// that lists its close, dropped from there and freed with the connection at the next drain; a client's until its
    /// backend goes: the next start or the endpoint's destruction (Huly QB-1284).
    stream
    open_bidirectional_stream() {
        return open_bidirectional_stream(0);
    }

    stream
    open_bidirectional_stream(std::uint64_t connection_id) {
        return open_stream(connection_id, qb::io::quic::stream_direction::bidirectional);
    }

    stream
    open_unidirectional_stream() {
        return open_unidirectional_stream(0);
    }

    stream
    open_unidirectional_stream(std::uint64_t connection_id) {
        return open_stream(connection_id, qb::io::quic::stream_direction::unidirectional);
    }

    void
    send_stream_data(std::uint64_t stream_id, std::span<const std::byte> data, bool fin = false) {
        send_stream_data(0, stream_id, data, fin);
    }

    void
    send_stream_data(std::uint64_t connection_id, std::uint64_t stream_id, std::span<const std::byte> data, bool fin = false) {
        if (!_backend_started) [[unlikely]]
            return on_one_handed_over([](endpoint &ep, auto... its) { ep.send_stream_data(its...); }, connection_id, stream_id, data, fin);
        send_to_the_backend(connection_id, stream_id, data, fin);
    }

    void
    send_stream_data(std::uint64_t stream_id, std::string_view data, bool fin = false) {
        send_stream_data(0, stream_id, data, fin);
    }

    void
    send_stream_data(std::uint64_t connection_id, std::uint64_t stream_id, std::string_view data, bool fin = false) {
        send_stream_data(connection_id, stream_id, std::span<const std::byte>(reinterpret_cast<const std::byte *>(data.data()), data.size()),
                         fin);
    }

    void
    extend_stream_credit(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t bytes) {
        if (!_backend_started) [[unlikely]]
            return on_one_handed_over([](endpoint &ep, auto... its) { ep.extend_stream_credit(its...); }, connection_id, stream_id, bytes);
        if (bytes == 0)
            return; // nothing to credit
        if (_draining_events) {
            // Under a dispatch -- a handler's credit, the registry's after each event it fed --: the drain on the stack
            // emits MAX_STREAM_DATA/MAX_DATA once for the batch after the handlers have unwound, and the credit asks it
            // for the events again, as it always did: what the backend queued under the credit is told in this call
            // also when no drain of packets follows to ask -- one failed in this drain, or a path that asks nothing took
            // the packets owed (`set_backend()`, a restart, the write before a `connected`). No call's scope: every
            // event drain runs under one already. No frame: no code of the program runs under a backend's own method,
            // and what act_on_backend()'s catch drains of the backend's refusal runs under frames of its own, which share
            // the drain's mark and read it as the program's code returns (Huly QB-1284).
            act_on_backend([&] { _backend->extend_stream_credit(connection_for(connection_id), stream_id, bytes); });
            _credit_packets_pending = true;
            _drain_events_again     = true;
            return;
        }
        credit_outside_a_dispatch(connection_id, stream_id, bytes);
    }

private:
    /// extend_stream_credit() outside every dispatch, out of line: a call of its own, whose frame the credit made under
    /// a dispatch -- the registry's, after each event it fed -- does not pay.
    QB_NOINLINE void
    credit_outside_a_dispatch(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t bytes) {
        // Its scope first, as every call's: at the top level the drain of act_on_backend()'s catch opened the outermost
        // one, whose end let a handler's held exception go on in place of the backend's refusal (Huly
        // QB-1283).
        bool        ended = false; // the mark of this call
        marked_call call{*this, ended};
        act_on_backend([&] { _backend->extend_stream_credit(connection_for(connection_id), stream_id, bytes); });
        _credit_packets_pending = true;
        // Outside a dispatch the credit flushes at once.
        drain_under(call.frame());
        call.finish();
    }

public:
    void
    reset_stream(std::uint64_t stream_id, std::uint64_t application_error_code = 0) {
        reset_stream(0, stream_id, application_error_code);
    }

    void
    reset_stream(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t application_error_code) {
        if (!_backend_started) [[unlikely]]
            return on_one_handed_over([](endpoint &ep, auto... its) { ep.reset_stream(its...); }, connection_id, stream_id,
                                      application_error_code);
        bool        ended = false; // the mark of this call
        marked_call call{*this, ended};
        act_on_backend([&] { _backend->reset_stream(connection_for(connection_id), stream_id, application_error_code); });
        drain_under(call.frame());
        call.finish();
    }

    void
    stop_stream(std::uint64_t stream_id, std::uint64_t application_error_code = 0) {
        stop_stream(0, stream_id, application_error_code);
    }

    void
    stop_stream(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t application_error_code) {
        if (!_backend_started) [[unlikely]]
            return on_one_handed_over([](endpoint &ep, auto... its) { ep.stop_stream(its...); }, connection_id, stream_id,
                                      application_error_code);
        bool        ended = false; // the mark of this call
        marked_call call{*this, ended};
        act_on_backend([&] { _backend->stop_stream(connection_for(connection_id), stream_id, application_error_code); });
        drain_under(call.frame());
        call.finish();
    }

    void
    send_datagram(std::span<const std::byte> data) {
        send_datagram(0, data);
    }

    void
    send_datagram(std::uint64_t connection_id, std::span<const std::byte> data) {
        if (!_backend_started) [[unlikely]]
            return on_one_handed_over([](endpoint &ep, auto... its) { ep.send_datagram(its...); }, connection_id, data);
        bool        ended = false; // the mark of this call
        marked_call call{*this, ended};
        act_on_backend([&] { _backend->send_datagram(connection_for(connection_id), data); });
        // Taken, as a stream's chunk: what fails after it is held (drain_backend()), never this send's
        // refusal (Huly QB-1283).
        drain_under(call.frame());
        call.finish();
    }

    void
    send_datagram(std::string_view data) {
        send_datagram(0, data);
    }

    void
    send_datagram(std::uint64_t connection_id, std::string_view data) {
        send_datagram(connection_id, std::span<const std::byte>(reinterpret_cast<const std::byte *>(data.data()), data.size()));
    }

    void
    close_connection(std::uint64_t connection_id, std::uint64_t application_error_code = 0, std::string_view reason = {}) {
        // Only a backend a start returned on has a connection to close: the native one maps a client's to its close(),
        // which reported the close of a connection that never was (Huly QB-1283).
        if (!_backend_started) [[unlikely]]
            return on_one_handed_over([](endpoint &ep, auto... its) { ep.close_connection(its...); }, connection_id, application_error_code,
                                      reason);
        bool        ended = false; // the mark of this call
        marked_call call{*this, ended};
        const auto  epoch = _transport_epoch;
        write_what_the_backend_owes();
        try {
            // Under that write a handler may have started another transport, withdrawn the backend or put one in its place,
            // started or not; or the transport failed, its close told: the connection named is gone (Huly QB-1398).
            if (_transport_epoch == epoch && !_transport_failed && serves_a_started_backend())
                _backend->close_connection(connection_for(connection_id), application_error_code, reason);
        } catch (...) {
            // Its own failure -- an allocation building the CONNECTION_CLOSE --: held, and what it queued before it --
            // the native one queues the close past such a failure -- drained and told before the call goes on with it,
            // as close() holds its backend's close (Huly QB-1283).
            hold("a QUIC endpoint backend's close_connection()");
        }
        drain_under(call.frame());
        call.finish();
    }

    /**
     * @brief Closes the endpoint: the backend sends what a close sends, the connections it ends are reported, the
     *        two watchers are stopped and the socket is closed.
     * @details The timer is kept from the drains: a closed backend still has a deadline (its closing period), and
     *          `drain_backend_packets()` armed the timer for it -- for the lines below to stop. Nothing is lost in
     *          a running program. But an endpoint with static storage -- an HTTP/3 client a program keeps there --
     *          is closed by its destructor AFTER its thread's `listener::current`, and a timer started there writes
     *          into the freed loop (Huly QB-1246); stopping one is safe. A handler told here that its connection
     *          ended does not start the endpoint again before it returns: its `connect()` or `listen()` says false --
     *          the close ended what was started under it: `end_close()` closed the socket the start had bound (Huly
     *          QB-1283) --; it starts once `close()` returned: a deferred call of its own, which may
     *          not run and must not outlive this endpoint (`qb::io::async::defer()`). The timer is put back as it was.
     *          Under a dispatch, that dispatch's drain tells the closes once its handler returned; a start from the
     *          same handler, before them, keeps those of a server's connections for the next drain
     *          (`restart_after_close()`).
     *
     *          It always ends (Huly QB-1283): what a handler under its drains throws is held, the watchers
     *          are stopped, the socket closed and the state closed -- also when the backend's own drain throws -- and
     *          then the held exception goes on, from the outermost call. Unwound from the drain, it left the endpoint
     *          half closed: `is_open()` true, its socket bound, no later `listen()` or `connect()` possible.
     *
     *          The closes are told before it returns, under a dispatch once that dispatch's handler returned -- unless the
     *          drain that tells them keeps failing: the endpoint's timer then makes it again until it completes, and the
     *          loop tells them, while the endpoint and its loop last (Huly QB-1284).
     */
    void
    close(std::uint64_t application_error_code = 0, std::string_view reason = {}) {
        let_deferred_closes_go();  // a close left to a later pass: this close tells it
        bool        ended = false; // the mark of this call
        marked_call call{*this, ended};
        ++_closing_depth; // end_close() takes it back, on every way out
        {
            struct close_tail {
                endpoint &owner;
                ~close_tail() noexcept {
                    owner.end_close();
                }
            } const tail{*this}; // destroyed after `aside`, on every way out
            // A failed transport has nothing left to send, and its close was told: the backend is not
            // closed again -- the next listen() or connect() starts a new one. Nor is a backend no start returned
            // on.
            // The timer set aside while the close drains, on either branch: what a drain that fails arms would start a
            // timer end_close() stops next -- in a static endpoint's destructor, on a loop already gone (Huly QB-1246;
            // QB-1283: the second branch drained with the timer in place).
            struct timer_aside {
                endpoint                          &owner;
                qb::io::async::event::timer *const held;

                explicit timer_aside(endpoint &ep) noexcept
                    : owner(ep)
                    , held(std::exchange(ep._timer_event, nullptr)) {}
                ~timer_aside() noexcept {
                    if (auto *const second = std::exchange(owner._timer_event, held))
                        listener::release(second->_interface); // a derived endpoint's, never a start's: not left armed (QB-1246)
                }
            };
            if (!_transport_failed && serves_a_started_backend()) {
                timer_aside const aside{*this};
                write_what_the_backend_owes();
                const bool had_kept_batch = !_batch.empty(); // from an earlier drain: under a batch's handler the passes
                                                             // below leave everything to the drain on the stack
                try {
                    // Read again: the transport may have failed under that write, its close told (Huly QB-1398), whose
                    // handler may have withdrawn the backend, or put another in place: this close is not that one's.
                    if (!_transport_failed && serves_a_started_backend()) {
                        its_generation_ended();
                        _backend->close(application_error_code, reason);
                    }
                } catch (...) {
                    // Its own failure -- an allocation in a server's loop over its connections --: held, and what it
                    // queued before it, closes and CONNECTION_CLOSEs, still drained (Huly QB-1283).
                    hold("a QUIC endpoint backend's close()");
                }
                if (!drain_under(call.frame()) && _backend && _backend_started) {
                    // Its packet drain failed: what the backend still holds -- its CONNECTION_CLOSE -- is taken once
                    // more, unflushed: end_close() writes it with the rest, dropping what the socket refuses.
                    // Flushed here, a client's refused write failed the transport and told its close a second
                    // time. From the backend it closed only: one a handler of the close put in place
                    // (`set_backend()`, no start returning under close()) holds nothing of this socket.
                    try {
                        _pending_udp_packets.take(*_backend);
                    } catch (...) {
                        hold("a QUIC endpoint's packet drain");
                    }
                }
                // The drain above may have spent its pass on a batch kept from an earlier drain, and asked the backend
                // nothing: the closes this close queued are fetched by a pass of their own. A peer that cannot be listed
                // while closing is skipped instead of kept, so it cannot hide the closes of peers already announced or
                // of the listener.
                if (had_kept_batch && _backend)
                    drain_events_under(call.frame());
                // The backend's drain of events that failed is made once more, whichever pass met the failure: the
                // closes are told before close() returns unless that one fails too, and then by the timer, which
                // end_close() arms for it (Huly QB-1284).
                if (_event_drain_failures > 0 && _backend)
                    drain_events_under(call.frame());
            } else if (closes_pending()) {
                timer_aside const aside{*this};
                drain_events_under(call.frame()); // what a start kept, whose backend then threw or failed: told before the end
            }
        }
        call.finish();
    }

    void
    on(qb::io::async::event::io const &event) {
        if (!_backend || !_socket.is_open())
            return;
        bool        ended = false;      // the mark of this call
        marked_call call{*this, ended}; // the listener contains what goes on from here (listener::on)
        handle_io(call.frame(), event);
        call.finish();
    }

    void
    on(qb::io::async::event::timer &) {
        if (_deferred_closes > 0) [[unlikely]] {
            if (tell_the_deferred_closes())
                return;
        }
        if (!_backend || !_socket.is_open()) { // closed, or its transport failed: no timeout of it is left to serve
            tell_what_a_failed_drain_left();
            return;
        }
        bool        ended = false; // the mark of this call
        marked_call call{*this, ended};
        try {
            _backend->on_timeout(std::chrono::steady_clock::now());
        } catch (...) {
            // Its own failure -- an allocation building a packet --: held, and the drains below still run and re-arm
            // the timer; unwound from here, nothing was written until a datagram came (Huly QB-1283).
            hold("a QUIC endpoint backend's on_timeout()");
        }
        drain_under(call.frame());
        retry_a_failed_pass(call.outermost());
        call.finish();
    }

private:
    /// A start whose backend started, before its first flush: made under a close's handler (`_closes_being_told`), the
    /// generation it begins is that handler's until the handler returns (`telling_a_close`). Its transport failing
    /// meanwhile -- at that first flush, at a send made right after, whatever fails first -- leaves its close to a later
    /// pass (`fail_transport()`): a client that starts again from each close is told one close a pass. Only the first
    /// flush was marked once, and a start whose send right after was refused had its closes told one after another in
    /// the call that told the first. Outside every close's handler no generation is a handler's: 0. A close's handler
    /// nested in another marks the innermost, the one that returns first. Not under `close()`, which refuses a start;
    /// a failure under a `close()` the handler makes is told by that close's drain (`_closing_depth`): its timer is
    /// set aside there, and a close left to it was told by nothing. A start that returns false or throws marks nothing:
    /// it began no generation.
    void
    begin_a_generation() noexcept {
        _started_under_a_close = _closes_being_told;
    }

    /// The later pass the closes a start under a close's handler left wait for (`_deferred_closes`): let go, and told
    /// here when the timer serves nothing else -- a transport that failed --: true, the pass is done; else by the
    /// timer's own drain.
    QB_NOINLINE QB_COLD bool
    tell_the_deferred_closes() {
        let_deferred_closes_go();
        if (_backend && _socket.is_open())
            return false;
        drain_events_at_the_timer();
        return true;
    }

    /// The timer's pass on a closed socket: the events a failed drain left in the backend -- a close()'s closes, which
    /// waited for a call of the program (Huly QB-1284) --, or the closes a set_backend() took out of that backend since,
    /// the streak ended with it. Else nothing. Out of line: an open endpoint's timer pays nothing for it.
    QB_NOINLINE QB_COLD void
    tell_what_a_failed_drain_left() {
        if (_event_drain_failures > 0 || closes_pending())
            drain_events_at_the_timer();
    }

    /// A timer pass that serves the closes alone: the event drain, a call of its own. One that fails arms the next, at
    /// its backoff (`an_event_drain_failed()`); one that completes arms nothing, unless its handlers start the endpoint.
    QB_NOINLINE QB_COLD void
    drain_events_at_the_timer() {
        bool        ended = false; // the mark of this call
        marked_call call{*this, ended};
        drain_events_under(call.frame());
        call.finish();
    }

    /// The first flush of a start whose backend started: the start stands whatever that flush throws -- an allocation
    /// refused --, which is logged: a packet drain that failed like any other, made again at the next writable event or by
    /// the timer its guard armed (`a_packet_drain_failed()`). Let go on from here, it told the program that nothing had
    /// started, and a native backend the program attached refused the start made again (Huly QB-1284).
    void
    flush_the_start() {
        try {
            drain_backend_packets();
        } catch (...) {
            qb::io::async::detail::log_handler_exception("a QUIC endpoint's first packet drain", "the start stands: the loop makes it again");
        }
    }

    /// What a start takes before it engages anything: a socket of its own, beside the one that a close its backend told left
    /// bound, and the two watchers, whose registration asks for memory. Until the start stands they are this object's: refused
    /// any of it, or its backend's start, the start leaves neither a socket nor a watcher behind it (Huly QB-1389).
    class taken_by_a_start {
        endpoint  &_owner;
        const bool _had_io;
        const bool _had_timer;

        static void
        give_back(auto *&watcher) noexcept {
            if (auto *const taken = std::exchange(watcher, nullptr))
                listener::release(taken->_interface);
        }

    public:
        qb::io::udp::socket socket;
        bool                stands = false;

        explicit taken_by_a_start(endpoint &owner) noexcept
            : _owner(owner)
            , _had_io(owner._io_event != nullptr)
            , _had_timer(owner._timer_event != nullptr) {}
        taken_by_a_start(taken_by_a_start const &)            = delete;
        taken_by_a_start &operator=(taken_by_a_start const &) = delete;
        ~taken_by_a_start() noexcept {
            if (stands)
                return;
            const int refusal = qb::io::socket::get_last_errno(); // what `listen()` and `connect()` leave to read
            if (socket.is_open())
                socket.close();
            if (!_had_io)
                give_back(_owner._io_event);
            if (!_had_timer)
                give_back(_owner._timer_event);
            qb::io::socket::set_last_errno(refusal);
        }
        /// The watchers, registered and not started: `register_io_watcher()` starts the socket's once the backend started.
        void
        watchers() {
            if (!_owner._io_event)
                _owner._io_event = &listener::current.registerEvent<qb::io::async::event::io>(_owner, socket.native_handle(), EV_READ);
            _owner.register_timer_watcher();
        }
    };

    /// Whether the last bind was refused by this endpoint's own socket: that of a close its backend told, still bound to `port`.
    [[nodiscard]] bool
    its_socket_holds(std::uint16_t port) const noexcept {
        return _socket.is_open() && port == _local_endpoint.port() && qb::io::socket::get_last_errno() == EADDRINUSE;
    }

    /**
     * @brief The start of `listen()` and of `connect()`, once its address is known: false when its socket cannot be bound or
     *        made non-blocking.
     * @details What may refuse it without the backend comes first -- the socket, then the watchers' memory --, and leaves
     *          everything as it was: a backend `given` since the close, which the program may have started, keeps its sessions,
     *          what it has still to tell and the socket it is served by (Huly QB-1389: cleared, dropped and closed before the
     *          address was read). The watchers come before the backend's start, never after: a native backend starts once, and
     *          one started by a start that then threw refused the next. Only then is a backend given taken out of what it did
     *          (`restart_after_close()`); one whose generation ended was before all this. Only a `listen()` on the port that the
     *          socket of a told close still holds lets that socket go first; refused even so -- another program's holds it
     *          too --, the backend given is served by none.
     * @param bind Binds the socket it is handed; `port` is the one it asks for, 0 for any.
     */
    template <typename Bind, typename Start>
    bool
    start_on_a_socket(const bool given, const bool serves, const std::uint16_t port, Bind const &bind, Start const &start) {
        if (_state != state::closed && _socket.is_open()) {
            static_cast<void>(bind(_socket)); // a live endpoint's: bound already, the system refuses it with its error
            return false;
        }
        taken_by_a_start taken{*this};
        if (bind(taken.socket) != 0) {
            if (!its_socket_holds(port))
                return false;
            release_closed_transport();
            if (bind(taken.socket) != 0)
                return false;
        }
        if (!configure_socket(taken.socket)) [[unlikely]]
            return false;
        taken.watchers();
        if (given) {
            restart_after_close();
            ensure_backend(); // its notice's handler may have taken the backend away
        }
        _socket = std::move(taken.socket);
        start_on_the_bound_socket(start);
        _state               = serves ? state::listening : state::connecting;
        _server_role         = serves;
        _open                = true;
        _transport_failed    = false;
        _listener_close_told = false;
        taken.stands         = true;
        register_io_watcher();
        register_timer_watcher();
        begin_a_generation();
        flush_the_start(); // it may fail the transport: that close's handler is held (Huly QB-1283)
        return true;
    }

    /// The backend given its settings, then started, on the socket just bound. What either throws goes on with nothing left
    /// bound -- the next start binds again (Huly QB-1283, QB-1389) --, nor an owned backend it may have started: the next one
    /// makes a fresh one. A backend whose `configure()` threw refused no start.
    template <typename Start>
    void
    start_on_the_bound_socket(Start const &start) {
        bool asked = false;
        try {
            _local_endpoint = _socket.local_endpoint();
            _backend->configure(_settings);
            asked = true;
            start();
        } catch (...) {
            std::unique_ptr<qb::io::quic::backend> none;
            let_go(its_socket::failed, _native_backend_owned ? &none : nullptr);
            if (asked)
                its_start_was_refused();
            throw;
        }
        _backend_started = true;
        _ask_the_backend = false; // the endpoint's own start serves it
        supersede_own_closes();   // the backend started
    }

    /// The start of `listen()`: false when the socket cannot be bound or made non-blocking; what the backend's start throws
    /// goes on, nothing left bound.
    bool
    start_listening(const bool given, qb::io::uri const &bind_uri, std::filesystem::path const &cert_file,
                    std::filesystem::path const &key_file, std::vector<std::string> const &alpn_protocols) {
        ensure_backend();
        qb::io::quic::tls_config tls; // before the socket is bound: what these copies throw leaves nothing to undo
        tls.certificate_file = cert_file;
        tls.private_key_file = key_file;
        return start_on_a_socket(
            given, true, bind_uri.u_port(), [&](qb::io::udp::socket &socket) { return socket.bind(bind_uri); },
            [&] { _backend->start_server(_local_endpoint, alpn_protocols, tls); });
    }

    /// The start of `connect()`: false when the address does not resolve or the socket cannot be bound or made non-blocking;
    /// what the backend's start throws goes on, nothing left bound.
    bool
    start_connecting(const bool given, qb::io::uri const &remote_uri, qb::io::quic::tls_config tls,
                     std::vector<std::string> const &alpn_protocols) {
        ensure_backend();
        qb::io::endpoint remote;
        if (!remote_uri.host().empty())
            remote = qb::io::endpoint(std::string(remote_uri.host()).c_str(), remote_uri.u_port());
        if (!remote)
            return false;
        if (tls.server_name.empty())
            tls.server_name.assign(remote_uri.host()); // before the socket is bound, as `start_listening()`'s copies
        qb::io::endpoint bind_any;
        bind_any.as_in(remote.af() == AF_INET ? "0.0.0.0" : "::", 0);
        return start_on_a_socket(
            given, false, 0, [&](qb::io::udp::socket &socket) { return socket.bind(bind_any); },
            [&] { _backend->start_client(_local_endpoint, remote, alpn_protocols, tls); });
    }

    /// The end of `close()`: the watchers stopped, what the close left unsent written once more
    /// (`write_what_the_close_left()`), the socket closed, the state closed. A server's connected peers stay
    /// -- a close under a dispatch tells each one's close after this, and only of a connection told connected
    /// --: the drain that tells them, or the next start, takes them out.
    void
    end_close() noexcept {
        let_go(its_socket::closed); // what a read owes first: a backend no start of the endpoint's own returned on too
        _state = state::closed;
        end_the_row(); // the batch being told, if any: its closes alone
        _open = false;
        --_closing_depth;
        // The close's own drains of the events failed, the timer aside: made again by it, from here on -- by the drain on
        // the stack when there is one (Huly QB-1284: the closes waited for another call of the program).
        if (_event_drain_failures > 0 && !_draining_events) [[unlikely]]
            retry_once_closed();
    }

    /// A call's own operation of the backend: what the backend queued before it failed -- a queue limit's close, a
    /// credit's failure closing the connection -- is drained before the failure goes on to the caller, whose refusal it
    /// still is: its packets at once, under a dispatch too (a credit's among them, whose own packets wait for the
    /// batch's end); its events told at once, or under a dispatch once the handler has returned (Huly QB-1283: it
    /// skipped the drains, and that close waited for the next datagram, call or the idle expiry). In line: clang left
    /// it out of line, a call and a frame more on every send (27 instructions on arm64); its catch stays out of the path.
    template <typename Op>
    QB_GNU_ALWAYS_INLINE void
    act_on_backend(Op &&op) {
        try {
            std::forward<Op>(op)();
        } catch (...) {
            drain_backend();
            throw;
        }
    }

    /// When the timer tries a failed packet drain again: 1 ms after the second failure of a streak, twice as long at
    /// each failure that follows, 1024 ms at most (Huly QB-1283).
    [[nodiscard]] qb::duration
    packet_drain_retry() const noexcept {
        return backoff(_packet_drain_failures < 2 ? 0 : _packet_drain_failures - 2);
    }

    /// 1 ms doubled `doublings` times, 1024 ms at most: how long a failure that lasts waits before it is tried again.
    [[nodiscard]] static qb::duration
    backoff(std::uint32_t doublings) noexcept {
        return std::chrono::milliseconds(std::int64_t{1} << std::min<std::uint32_t>(doublings, 10));
    }

    /// The end of a timer pass: one that held a failure -- its timeout, a drain, a handler -- and left the backend's
    /// deadline in the past is tried again no sooner than a backoff the passes that failed in a row lengthen (1 ms,
    /// doubled, 1024 ms at most). Re-armed at that deadline, a lasting failure -- an allocation building a close's
    /// event -- ran the timer at every loop pass, a held exception and a log line each (Huly QB-1283).
    /// The instant is fixed here, and no re-arm moves it. Any other pass ends the streak.
    void
    retry_a_failed_pass(const bool outermost) noexcept {
        bool spinning = false;
        if (outermost && _held && _backend && _timer_event && _socket.is_open()) {
            try {
                spinning = _backend->next_timeout() <= std::chrono::steady_clock::now();
            } catch (...) {
                spinning = true; // its deadline could not be read: waited for all the same
            }
        }
        if (!spinning) {
            _timer_failures = 0;
            return;
        }
        if (_timer_failures < std::numeric_limits<std::uint32_t>::max())
            ++_timer_failures;
        const auto wait = backoff(_timer_failures - 1);
        _timer_retry_at = std::chrono::steady_clock::now() + std::chrono::duration_cast<std::chrono::steady_clock::duration>(wait);
        try {
            arm_timer(); // its floor: no sooner than that instant
        } catch (...) {
            // Its deadline could not be read: tried again at that instant all the same (Huly QB-1283: nothing was
            // armed, and only a drain tried the pass again).
            start_timer(wait);
        }
    }

    /// A send refused for the datagram itself -- its size: EMSGSIZE, WSAEMSGSIZE --, not for its peer: a write that
    /// cannot fail the transport -- a close's last one, a told client's (`flush_udp_packets()`) -- drops that datagram
    /// alone and goes on (Huly QB-1283). Never the native backend's: qb asks for no unfragmented
    /// datagram, and its packets are 1452 bytes at most.
    [[nodiscard]] static bool
    a_datagrams_own_send_error(int error) noexcept {
#ifdef _WIN32
        return error == WSAEMSGSIZE;
#else
        return error == EMSGSIZE;
#endif
    }

    /// The largest payload a UDP datagram carries -- an IPv6 one: 65535 bytes less its 8-byte header (IPv4's is
    /// `qb::io::udp::socket::MaxDatagramSize`, 65507) --, the bound RFC 9000 sets on max_udp_payload_size.
    static constexpr std::size_t largest_udp_payload = 65527;

    /// What a read reports of ONE datagram, not of the socket, on Windows: one larger than the buffer (WSAEMSGSIZE:
    /// truncated and gone), the ICMP report of an earlier send -- a port unreachable (WSAECONNRESET, should
    /// SIO_UDP_CONNRESET not have been turned off), a time to live expired (WSAENETRESET): anyone on the path can send
    /// one. That datagram is dropped and the read goes on -- never the client's transport (Huly QB-1283).
    /// POSIX reports none of them on an unconnected socket.
    [[nodiscard]] static bool
    a_datagrams_own_error([[maybe_unused]] int error) noexcept {
#ifdef _WIN32
        return error == WSAEMSGSIZE || error == WSAECONNRESET || error == WSAENETRESET;
#else
        return false;
#endif
    }

    /// The readable / writable event of the socket (`on(event::io)`).
    void
    handle_io(const detail::endpoint_own_mark frame, qb::io::async::event::io const &event) {
        if (::qb::io::async::detail::killed_by_its_loop(event._revents)) [[unlikely]]
            return fail_on_the_loops_kill();
        int        read_error = 0; // a client's hard read error: its transport fails once what came before it is drained
        const auto epoch      = _transport_epoch;
        if (event._revents & EV_READ) {
            std::uint64_t budget = _settings.udp_rx_batch_size ? _settings.udp_rx_batch_size : std::numeric_limits<std::uint64_t>::max();
            // Reused across the batch and left UNINITIALISED on purpose: only the
            // `ret` bytes recvfrom writes are ever read. The previous per-iteration
            // `buffer{}` value-initialised all 64 KiB up to udp_rx_batch_size times
            // per readable event (~16 MiB of pointless zeroing) for datagrams that
            // are ≤1500 B on the wire. Sized for the largest UDP payload: one past IPv4's 65507 bytes was truncated on
            // Linux and macOS, refused on Windows (WSAEMSGSIZE), where a client then failed its
            // transport.
            std::array<std::byte, largest_udp_payload> buffer;
            while (budget-- > 0) {
                qb::io::endpoint remote;
                const auto       ret = _socket.read(buffer.data(), buffer.size(), remote);
                if (ret < 0) {
                    if (qb::io::socket::not_recv_error(qb::io::socket::get_last_errno()))
                        break;
                    if (a_datagrams_own_error(qb::io::socket::get_last_errno()))
                        continue; // that datagram's, not the socket's: dropped, the read goes on
                    // A per-peer recv error on a server's shared listener socket must
                    // not tear down every connection either — stop this batch and retry
                    // on the next readable event. Only a client's own connection is
                    // terminal on a hard read error.
                    if (_server_role)
                        break;
                    // The client's socket failed: its transport, as a failed write's (Huly QB-1283) --
                    // close() wrote a CONNECTION_CLOSE through the failed socket, told the close as an application
                    // close of code (uint64_t)-1, and a reconnect from that close's handler was refused (close() runs)
                    // --, once what was read before it is drained: the connection was alive when it
                    // came.
                    read_error = qb::io::socket::get_last_errno();
                    break;
                }
                if (ret == 0)
                    break;
                try {
                    _backend->on_udp_datagram(
                        {remote, _local_endpoint, std::span<const std::byte>(buffer.data(), static_cast<std::size_t>(ret))});
                } catch (...) {
                    // Its own failure -- an allocation building the packet it answers with --: held, and the drains
                    // below still run, the timer re-armed (Huly QB-1283).
                    hold("a QUIC endpoint backend's on_udp_datagram()");
                    break;
                }
            }
        }
        if (event._revents & EV_WRITE)
            flush_udp_packets();
        if (_drain_depth > 0 || _packet_drain_failures > 0) [[unlikely]] {
            // Packets first, as a call's two drains: under a drain already on the stack -- a handler or a hook that runs
            // the loop -- the events below wait for that drain, and the packets must not; and after a packet drain that
            // failed, this one is its retry, never behind handlers.
            drain_under(frame); // what its packet drain throws is held: the read's own failure below still runs
        } else {
            // The read's events first, then its packets: nothing is written before the handlers of what was read. An
            // acknowledgement written first went alone -- the answer a handler sends next carries none, and waits
            // behind it at the library's pacer, sometimes past the pass --, where the answer written first carries it.
            // The packets are owed from here (`_credit_packets_pending`): the first packet drain takes them -- a
            // handler's send; a close, a start or a backend put in place from a handler, and a `connected` the read
            // completes (`write_what_the_backend_owes()`); or the one that follows the first pass of the events, told
            // or not. A handler's `stats()` reads the backend: what the read received, not yet what it writes.
            struct owing {
                bool &owed;
                ~owing() noexcept {
                    owed = false;
                }
            } const this_read{_read_packets_owed = true};
            _credit_packets_pending = true;
            drain_events_under(frame);
        }
        if (read_error != 0 && _transport_epoch == epoch && _socket.is_open()) [[unlikely]] { // still the transport it came from
            fail_its_socket(static_cast<std::uint64_t>(read_error), "QUIC UDP read failed");
            drain_what_a_failed_transport_queued(); // the watcher's call drains nothing after this (Huly QB-1284)
        }
    }

    /// What an open returns of its backend: the connection it opened on, and the stream. Two registers, on every open.
    struct opened_on {
        std::uint64_t connection_id;
        std::uint64_t stream_id;
    };
    // The handle carries the connection the backend opened on: on a server, connection 0 is resolved to
    // the sole connected peer first, and an open with no such peer has nothing to return but an error.
    stream
    open_stream(std::uint64_t connection_id, qb::io::quic::stream_direction direction) {
        const auto [target, id] =
            _backend_started ? open_on_the_backend(connection_id, direction) : open_on_one_handed_over(connection_id, direction);
        return {target, id, direction, qb::io::quic::stream_origin::local};
    }
    /// `open_stream()`, once its caller has read that the backend is started.
    [[nodiscard]] QB_GNU_ALWAYS_INLINE opened_on
    open_on_the_backend(std::uint64_t connection_id, qb::io::quic::stream_direction direction) {
        if (_transport_failed) [[unlikely]] // its connection is gone: no stream of it to open
            throw std::runtime_error("Cannot open a QUIC stream: its transport failed");
        const auto target = connection_for(connection_id);
        // A server opens on a peer it told `connected` and has not told closed: the backend cannot tell a close it listed
        // from one the endpoint told, and a peer whose close is told -- from its own `connection_closed` too -- would keep
        // a facade's session nothing clears. Its peers are erased before their close is told (Huly QB-1284).
        if (_server_role && !is_connected_peer(target)) // connection 0 too: no peer has that id
            return open_on_no_listed_peer(target, direction);
        return {target, _backend->open_stream(target, direction)};
    }

    /// An event's payload, as the event types carry it.
    [[nodiscard]] static std::string_view
    payload_of(qb::io::quic::backend_event const &event) noexcept {
        return {reinterpret_cast<const char *>(event.payload.data()), event.payload.size()};
    }

    // The stream limit this side opens to (Huly QB-1284). At the end of the class: the lines other repositories cite
    // above it do not move.

protected:
    virtual void
    dispatch(event::stream_limit_raised const &) {}
    /// The peer's STOP_SENDING, at its receipt (`event::peer_stop_sending`, Huly QB-1284). Default: nothing.
    virtual void
    dispatch(event::peer_stop_sending const &) {}

public:
    /// How many bidirectional streams this side may still open on the connection -- the limit its peer set, cumulative
    /// and raised by MAX_STREAMS as streams end (RFC 9000 section 4.6; `event::stream_limit_raised`), less the streams
    /// this side opened --: an open past it throws. 0 when that is spent AND when the connection is not up (no start,
    /// transport failed, closing, draining, ended with no CONNECTION_CLOSE; at `connected` too, the peer's close read with
    /// the handshake -- an open there is still taken, inert, as `open_bidirectional_stream()` says): one value for both; 1
    /// and more: a live connection. No value: no credit told (QB-1284). Id 0: a client's, or a server's sole peer.
    [[nodiscard]] std::optional<std::uint64_t>
    bidirectional_streams_left(std::uint64_t connection_id = 0) const noexcept {
        return streams_left(connection_id, qb::io::quic::stream_direction::bidirectional);
    }
    /// The same for unidirectional streams (`open_unidirectional_stream()`).
    [[nodiscard]] std::optional<std::uint64_t>
    unidirectional_streams_left(std::uint64_t connection_id = 0) const noexcept {
        return streams_left(connection_id, qb::io::quic::stream_direction::unidirectional);
    }

    /// The peer's address on the named connection, for a log or a limit: one the peer has proven it receives at, by the
    /// handshake, then on its new path once that is validated (RFC 9000 section 9). No value: no such connection -- none
    /// started, its handshake not completed, its close told, the transport failed --, or a backend that tells none. Id 0: a
    /// client's, or a server's sole peer (Huly QB-1379).
    [[nodiscard]] std::optional<qb::io::endpoint>
    peer_endpoint(std::uint64_t connection_id = 0) const noexcept {
        if (!serves_a_started_backend() || _transport_failed || _client_close_told)
            return std::nullopt;
        return _backend->peer_endpoint(connection_for(connection_id));
    }

private:
    [[nodiscard]] std::optional<std::uint64_t>
    streams_left(std::uint64_t connection_id, qb::io::quic::stream_direction direction) const noexcept {
        if (!serves_a_started_backend() || _transport_failed)
            return 0; // nothing can be opened, whatever the backend tells
        return _backend->local_streams_left(connection_for(connection_id), direction);
    }

    // The endpoint's lifetime against its own frames (Huly QB-1284). At the end of the class: the lines other
    // repositories cite above it do not move.

public:
    /**
     * @brief A frame of the endpoint around code of the program it runs -- a handler, a hook, a session's callback or
     *        destructor --, ended as that code returns (Huly QB-1284).
     * @details The endpoint is destroyed from outside its own frames. Every frame of the endpoint has a mark the destructor
     *          sets: a frame the program builds -- a call's scope, this one -- is a node of the endpoint's chain of live
     *          frames (`detail::endpoint_frame`) and has its own; the frames the endpoint's own functions hold on a stack
     *          -- a call, a drain, each handler they run -- share one, their outermost's (`detail::endpoint_own_frame`). A
     *          frame reads its mark first when control returns to it -- set, the process
     *          stops with one line on stderr (`detail::refuse_endpoint_destroyed_under_its_frames()`), in every build,
     *          before anything of the endpoint is read. In 3.3.0 such a frame read the freed endpoint: a use-after-free,
     *          silent or a crash by luck. A frame that never returns stops nothing: `std::exit()` from a handler destroys
     *          a static endpoint, a heap one a static owns or a thread_local one under frames that never resume, and the
     *          process exits as it was asked to.
     *
     *          qb's own frames are tight: nothing of the endpoint is read between the return of the program's code and the
     *          end of its frame. A class derived from the endpoint that runs the program's code and then reads its own
     *          state does one of two things: it takes a `handler_frame` around that call --
     *          `{ const handler_frame frame{*this}; route(request); }` --, and a destruction from that code is refused as
     *          the frame ends; or it documents that its instances are never destroyed from that code, and such a
     *          destruction is undefined behaviour, as it was in 3.3.0. The frame spans no suspension: a coroutine that
     *          takes it around an awaited call keeps it in the coroutine's frame across the `co_await`, and the endpoint
     *          destroyed meanwhile -- from outside every handler too, a legitimate destruction -- stops the process as the
     *          frame ends, with its own line; end the frame before the `co_await`, or keep the endpoint alive until the
     *          coroutine has resumed past it or been destroyed. A backend's own methods are outside the rule: no
     *          code of the program runs under them with qb's backend.
     *
     *          A handler that ends the endpoint's life hands it over instead:
     *          `qb::io::async::defer([doomed = std::shared_ptr<Endpoint>(std::move(owned))] {})` destroys it at the end
     *          of the loop's turn; or the program holds it by a `std::shared_ptr` that one holder keeps across the
     *          dispatch -- the handler drops its own, the last holder destroys it after the dispatch.
     */
    class handler_frame {
    public:
        explicit handler_frame(endpoint &owner) noexcept
            : _frame(owner._frames) {}
        handler_frame(handler_frame const &)            = delete;
        handler_frame &operator=(handler_frame const &) = delete;
        handler_frame(handler_frame &&)                 = delete;
        handler_frame &operator=(handler_frame &&)      = delete;
        ~handler_frame() noexcept {
            _frame.leave(); // its own mark first: the endpoint is never read after a destruction under it
        }

    private:
        detail::endpoint_frame _frame;
    };

private:
    /// The destructor's close(), under a call's scope of its own: what close() meets is held, and the scope logs it. Its
    /// frame ends with it, before the destructor marks the frames it is destroyed under.
    void
    close_as_it_is_destroyed() {
        bool        ended = false; // the mark of this call
        marked_call call{*this, ended};
        close();
    }

protected:
    /// An event a class derived from the endpoint dispatches from its own code, built in place, when the call reaches
    /// this template: its handler then runs under a frame of the endpoint, as every dispatch the endpoint makes
    /// (`tell()`) -- the endpoint destroyed by the handler is refused as the handler returns, before anything of the
    /// endpoint is read (Huly QB-1284). The call reaches it written `endpoint::dispatch(event{...})`, or unqualified in
    /// a class that declares no `dispatch` of its own: a temporary binds here before it binds a handler's `const &`.
    /// A class that overrides a handler hides this template, as it hides every `dispatch` of the endpoint's: its own
    /// unqualified `dispatch(event{...})` is that handler, called bare, under no frame -- and so is an event the class
    /// names, in any class. Nothing of the endpoint runs between such a call and the handler: an endpoint destroyed by
    /// it is refused where the nearest frame under the call ends -- a dispatch the endpoint made, a call of it --, and
    /// by nothing when the class called from outside every frame.
    ///
    /// It takes the endpoint's own events and no other type (`detail::endpoint_event`): 3.3.0 had no `dispatch` that
    /// took a type of the program's, and a class written against it -- `using endpoint::dispatch;` beside a `dispatch`
    /// of its own for a type of its own, called with a temporary -- reaches its own function. Taking every type, this
    /// template took that temporary before the class's `const &` overload, and the class was refused inside this
    /// header, where no handler of the endpoint takes the type.
    template <typename Event>
    requires(!std::is_lvalue_reference_v<Event> && detail::endpoint_event<std::remove_cv_t<Event>>)
    void
    dispatch(Event &&event) {
        own_frame frame{*this};
        tell(frame.frame, static_cast<Event const &>(event));
    }

private:
    /// A frame of the endpoint's own for a function that no call's scope covers, ended as the function returns
    /// (`detail::endpoint_own_frame`): the outermost of its stack, or under the one that is.
    struct own_frame {
        detail::endpoint_own_frame frame;
        explicit own_frame(endpoint &owner) noexcept
            : frame(owner._own_frames) {}
        own_frame(own_frame const &)            = delete;
        own_frame &operator=(own_frame const &) = delete;
        ~own_frame() noexcept {
            frame.leave();
        }
    };

    /// The program's code, run under a frame of the endpoint's own: as it returns, or throws, the frame's mark is read
    /// before anything of the endpoint (Huly QB-1284).
    struct programs_code {
        const detail::endpoint_own_mark frame;
        ~programs_code() noexcept {
            frame.returned();
        }
    };

    /// One call of the endpoint that the endpoint makes itself -- every public call that drains or dispatches, a failed
    /// transport's tell, the destructor's close --: `call_scope`'s rule for what a dispatch under it throws, with a frame
    /// of the endpoint's own in place of a node (`detail::endpoint_own_frame`). Never kept across a suspension: an
    /// automatic object of a function of the endpoint.
    class marked_call {
    public:
        /// A call made under another of the endpoint's is that call's: it counts nothing, holds nothing and reads
        /// nothing at its end -- the outermost call does, once for both (a flush and its send are one operation).
        /// `ended`: the mark of the call's frame when it is the outermost of its stack, a local of the function that
        /// makes the call, beside it. The endpoint keeps its address, so it lives in memory; the call, which nothing
        /// names, does not: what it read of the endpoint as it began stays in registers.
        QB_GNU_ALWAYS_INLINE
        marked_call(endpoint &owner, bool &ended) noexcept
            : _owner(owner)
            , _outermost(owner._call_depth == 0)
            , _first(owner._own_frames == nullptr)
            , _mark(_first ? &ended : owner._own_frames) {
            if (_first)
                detail::name_own_mark(owner._own_frames, ended);
            if (_outermost)
                ++owner._call_depth;
        }
        marked_call(marked_call const &)            = delete;
        marked_call &operator=(marked_call const &) = delete;

        QB_GNU_ALWAYS_INLINE ~marked_call() noexcept {
            if (!_open)
                return;
            if (!_outermost) {
                leave_under_a_call();
                return;
            }
            leave(); // the stop, if the endpoint was destroyed under this call: before anything of it is touched
            --_owner._call_depth;
            if (_owner._held) [[unlikely]]
                _owner.drop_held("logged: the call it was held for ended without it");
        }

        /// The call's own work is done: `call_scope::finish()`. In line -- a count given back and one test --; what the
        /// outermost call does with an exception it held is out of line.
        QB_GNU_ALWAYS_INLINE void
        finish() {
            if (!_open)
                return;
            _open = false;
            if (!_outermost) {
                leave_under_a_call();
                return;
            }
            leave(); // the stop, if the endpoint was destroyed under this call: before anything of it is touched
            --_owner._call_depth;
            if (_owner._held) [[unlikely]]
                _owner.let_go_on_what_a_call_held();
        }

        [[nodiscard]] bool
        outermost() const noexcept {
            return _outermost;
        }

        /// The call's frame: what the call runs of the program's code runs under it.
        [[nodiscard]] detail::endpoint_own_mark
        frame() const noexcept {
            return detail::endpoint_own_mark{_mark};
        }

    private:
        /// The mark read first, then the endpoint's pointer to it cleared when this call set it.
        QB_GNU_ALWAYS_INLINE void
        leave() noexcept {
            frame().returned();
            if (_first)
                _owner._own_frames = nullptr;
        }
        /// Under another call of the endpoint: nothing read (`detail::endpoint_own_frame::leave_under_a_call()`).
        QB_GNU_ALWAYS_INLINE void
        leave_under_a_call() noexcept {
            if (_first)
                leave();
        }

        endpoint   &_owner;
        const bool  _outermost;
        const bool  _first; ///< no own frame of the endpoint was on the stack: the endpoint points to this call's mark
        bool *const _mark;
        bool        _open = true;
    };

    /// A `marked_call` with its mark in it, for a call that is handed from one function to another (the registry's,
    /// io_handler.h). Its end out of line: the registry opens one only where no call of the endpoint is open, and in
    /// line every function that may open one kept the call's fields in registers it saved and restored at each event
    /// it was told.
    class own_call {
    public:
        explicit own_call(endpoint &owner) noexcept
            : _call(owner, _ended) {}
        own_call(own_call const &)            = delete;
        own_call &operator=(own_call const &) = delete;
        QB_NOINLINE ~own_call() noexcept {}

        QB_NOINLINE void
        finish() {
            _call.finish();
        }
        [[nodiscard]] bool
        outermost() const noexcept {
            return _call.outermost();
        }
        [[nodiscard]] detail::endpoint_own_mark
        frame() const noexcept {
            return _call.frame();
        }

    private:
        bool        _ended = false;
        marked_call _call;
    };

    /// The outermost call is done, and a dispatch under it threw: that exception goes on from here -- or is logged,
    /// during an unwinding, where a second exception would end the process (`call_scope::finish()`).
    QB_NOINLINE QB_COLD void
    let_go_on_what_a_call_held() {
        if (std::uncaught_exceptions() != 0) {
            drop_held("logged: std::uncaught_exceptions() != 0 -- a destructor during an unwinding");
            return;
        }
        _held_by = nullptr;
        std::rethrow_exception(std::exchange(_held, nullptr));
    }

    /// Every dispatch the endpoint makes of an event -- one it builds in place or one it names -- goes through here: the
    /// handler runs under the frame of the function that tells it, whose mark is read as the handler returns or throws,
    /// before anything of the endpoint (Huly QB-1284). No site of the endpoint calls `dispatch()` itself: an event a
    /// site had named would bind the handler bare, around the frame.
    template <typename Event>
    QB_GNU_ALWAYS_INLINE void
    tell(const detail::endpoint_own_mark frame, Event const &event) {
        const programs_code under{frame};
        dispatch(event); // a named event: the handler itself
    }

    /// An event told last in its function: its handler runs, and nothing of the endpoint is read after it before the
    /// frame's mark is -- by the batch's loop before its next event, at its end or in its catch (`tell_batch()`).
    template <typename Event>
    QB_GNU_ALWAYS_INLINE void
    tell_last(Event const &event) {
        dispatch(event); // a named event: the handler itself
    }

    /// The hook a drain runs: the frame's mark read as it returns (Huly QB-1284).
    void
    tell_after_dispatch_events(const detail::endpoint_own_mark frame) {
        const programs_code under{frame};
        after_dispatch_events();
    }

    detail::endpoint_frame *_frames     = nullptr; ///< the chain of the frames the program built, the latest first
    bool                   *_own_frames = nullptr; ///< the mark of its outermost own frame on the stack, if any

    /// This side's socket failed -- a failed read or write, the loop's kill: the transport fails with the system's error,
    /// its space told (`close_code_space::system`, Huly QB-1284).
    void
    fail_its_socket(std::uint64_t error, std::string_view words) {
        fail_transport(error, words, qb::io::quic::close_code_space::system);
    }

    /// A close's code and the space it is a code of (Huly QB-1284).
    static void
    set_code(qb::io::quic::backend_event &event, std::uint64_t code, qb::io::quic::close_code_space space) noexcept {
        event.error_code = code;
        event.code_space = space;
    }

    /// The listener's close: its code and the code's space, kept for the closes a restart makes for its peers.
    void
    keep_the_listeners_close_code(qb::io::quic::backend_event const &event) noexcept {
        _listener_close_code  = event.error_code;
        _listener_close_space = event.code_space;
    }

    // A server's peers told `connected` and not told closed (`_connected_peers`), each once: a `connected` lists its
    // peer, a close forgets it, an open asks for it -- each a search, O(1) expected whatever the number of the peers and
    // the order of their closes (Huly QB-1284). The closes made from them -- a failed transport's, a restart's -- come in
    // the order of their ids: sorted once, where they are made. The listing and the forgetting are forced in line where
    // an event is told: g++ left them out of line when the batch's loop changed its inline budget, and the loop then
    // paid one instruction more an event.
    QB_GNU_ALWAYS_INLINE void
    list_connected_peer(std::uint64_t peer) {
        static_cast<void>(_connected_peers.add(peer));
    }

    [[nodiscard]] QB_GNU_ALWAYS_INLINE bool
    forget_connected_peer(std::uint64_t peer) noexcept {
        return _connected_peers.remove(peer);
    }

    [[nodiscard]] bool
    is_connected_peer(std::uint64_t peer) const noexcept {
        return _connected_peers.contains(peer);
    }

    /// A server's failed transport (`fail_transport()`, Huly QB-1284): each peer it told `connected` and has not told
    /// closed, its close queued first, in the order of their ids. Returns how many closes waited before them.
    std::size_t
    queue_a_failed_servers_peers(std::uint64_t error_code, std::string_view reason, qb::io::quic::close_code_space space) noexcept {
        const auto before = _pending_closes.size();
        if (_server_role)
            queue_each_peers_close(error_code, reason, space);
        return before;
    }

    /// The closes a failed transport queued, told under a drain -- the hooks after a drain run after them (Huly QB-1284):
    /// a drain on the stack tells them after its handler; a call of the endpoint open around this one, whose own event
    /// drain and reap follow its packet drain, tells them there, its hooks once; with neither -- a class's own call
    /// outside any call of the endpoint -- a drain of their own, here. The watcher's call drains nothing after the loop's
    /// kill or a failed read: those drain them themselves (`drain_what_a_failed_transport_queued()`).
    void
    tell_what_a_failed_transport_queued() {
        if (!closes_pending())
            return;
        if (_draining_events || _drain_depth > 0) {
            _drain_events_again = true;
            return;
        }
        if (_call_depth > 0)
            return; // the call around this one -- its own scope finished -- drains them
        drain_backend_events();
    }

    /// The closes a failed transport queued, told here under a drain of their own -- where the call that failed it drains
    /// nothing after it: the watcher's, on the loop's kill or a failed read (Huly QB-1284) --; a drain on the stack tells
    /// them after its handler.
    void
    drain_what_a_failed_transport_queued() {
        if (closes_pending() && !_draining_events && _drain_depth == 0)
            drain_backend_events();
    }

    /// A failed transport's own close, told now -- its allocation failed: connection 0's alone (Huly QB-1284). Its words
    /// are built first, apart from the telling: where they cannot be -- a second allocation that fails --, the close is
    /// told without them. Built in the try that tells, they lost the close: the transport failed, nobody told.
    void
    dispatch_a_failed_transports_close(const detail::endpoint_own_mark frame, std::uint64_t error_code, std::string_view reason,
                                       qb::io::quic::close_code_space space) {
        std::string words;
        try {
            words.assign(reason);
        } catch (...) { // told without its words
        }
        try {
            tell_a_close(frame, qb::io::async::quic::event::connection_closed{
                                    0, qb::io::quic::disconnect_reason::transport_error, error_code, std::move(words), space
                                });
        } catch (...) {
            hold("a QUIC endpoint's on(connection_closed) for its failed transport");
        }
    }

    // The loop's kill of the endpoint's watcher (Huly QB-1284). At the end of the class: the lines other repositories
    // cite above it do not move.

    /**
     * @brief The loop killed this endpoint's watcher: its transport fails -- never readiness (Huly QB-1284).
     * @details `fd_kill()` stops the watcher, then feeds it EV_ERROR, EV_READ and EV_WRITE, for a socket its backend cannot
     *          watch (epoll's watch limit or ENOMEM, kqueue's registration error, select or poll out of memory) or found
     *          closed. 3.3.0 read the kill as readiness: nothing to read, nothing written, and the watcher, never started
     *          again, heard nothing more -- every connection silent until its idle timeout, nobody told. The error is
     *          `set_killed_error()`'s for the socket: EBADF (WSAENOTSOCK) for one gone, else ENOMEM (WSAENOBUFS); the
     *          words say who refused it. A client's transport fails as a failed read fails it (`fail_transport()`). A
     *          server tells each connected peer its own close first -- each once, in the order of their ids, from what
     *          was connected when the kill came --, then its own close (connection 0) once, so that a facade clears each
     *          peer's sessions at that peer's close, then tells it, as for any connection's end, and the endpoint's close
     *          finds none left. A handler that closes the endpoint under those closes is served the rest of them; one that
     *          starts it again supersedes the endpoint's own close, as any start after a close does -- told after the start
     *          it would read as the new listener's failure --: the owner hears the remaining peers' closes, not connection
     *          0's. An allocation that fails while the closes are made: connection 0's close alone, every session cleared
     *          by it. The watcher is never started again here; a `listen()` or `connect()` starts the next transport, what
     *          the backend still holds of the old one taken out as after any close -- an endpoint's own native backend
     *          replaced, its connections freed with it; an injected one is the caller's.
     */
    QB_NOINLINE QB_COLD void
    fail_on_the_loops_kill() {
        constexpr std::string_view words  = "the QUIC endpoint's UDP socket was refused by its event loop";
        const auto                 handle = static_cast<unsigned long long>(_socket.native_handle());
        const auto                 error  = static_cast<std::uint64_t>(::qb::io::async::detail::set_killed_error(handle));
        fail_its_socket(error, words); // each peer's close, then its own, queued
        drain_what_a_failed_transport_queued();
    }

    /// Each connected peer's close, queued in the order of their ids -- the endpoint's own follows them. All or none: an
    /// allocation that fails leaves connection 0's close to end them.
    void
    queue_each_peers_close(std::uint64_t error, std::string_view words, qb::io::quic::close_code_space space) noexcept {
        const auto before = _pending_closes.size();
        try {
            _pending_closes.reserve(before + _connected_peers.size() + 1); // the endpoint's own too
            for (const auto peer : _connected_peers.in_id_order()) {
                pending_close close;
                close.event.type              = qb::io::quic::backend_event::kind::connection_closed;
                close.event.connection_id     = peer;
                close.event.error_code        = error;
                close.event.text              = std::string(words);
                close.event.connection_reason = qb::io::quic::disconnect_reason::transport_error;
                close.event.code_space        = space; // the failure's
                _pending_closes.push_back(std::move(close));
            }
        } catch (...) {
            // An allocation that failed (quic-native-alloc-failure replaces operator new): connection 0's close then comes
            // alone, and the facades' clearSessions() for it ends every session.
            _pending_closes.erase(_pending_closes.begin() + static_cast<std::ptrdiff_t>(before), _pending_closes.end());
        }
    }

    /// The closes a set_backend() was refused the memory to keep, told from the set of the peers itself, which asks for
    /// none (Huly QB-1284): each made with the reason and the code of the listener's close, in no order. A start or a
    /// set_backend() from one of their handlers takes the rest out as usual, and none is left here.
    QB_NOINLINE QB_COLD void
    tell_the_peers_closes(const detail::endpoint_own_mark frame) {
        while (!_connected_peers.empty()) {
            const auto peer = _connected_peers.any();
            static_cast<void>(forget_connected_peer(peer));
            try {
                tell_a_close(frame, qb::io::async::quic::event::connection_closed{
                                        peer,
                                        _listener_close_reason == qb::io::quic::disconnect_reason::none
                                            ? qb::io::quic::disconnect_reason::transport_error
                                            : _listener_close_reason,
                                        _listener_close_code, std::string{}, _listener_close_space
                                    });
            } catch (...) {
                hold("a QUIC endpoint's on(connection_closed) of a close left to tell");
            }
        }
        _peers_close_owed = false;
    }

    /// qb's registry of stream sessions (`io_handler`) takes the endpoint's own frames and calls, as the endpoint's
    /// functions do: none of its functions suspends.
    template <typename, typename>
    friend class io_handler;
    template <typename, typename>
    friend class server; // it is one from its construction (`server_role()`)

    template <typename>
    friend struct endpoint_test_peer;

    // A backend put in place on a live endpoint (Huly QB-1284). At the end of the class: the lines other repositories
    // cite above it do not move.

    /// `set_backend()` on a live endpoint: what a read left the old backend to write is that generation's last write,
    /// made under the rules of a told close's last write -- a datagram the system refuses is dropped, the transport not
    /// failed for it --, and the old generation's end is not told, as the method says. The socket is kept and serves the
    /// next backend under the rules of any transport: a socket that cannot serve it fails at that backend's own first
    /// write, told as its failure. Before, a client whose read's datagram the system refused there failed its transport
    /// under the new backend: the endpoint closed, the new backend never served, the old failure told after it.
    QB_NOINLINE QB_COLD void
    hand_the_socket_on(std::unique_ptr<qb::io::quic::backend> &next) noexcept {
        const bool told = std::exchange(_socket_close_told, true); // false on a live endpoint: a told close closed it
        let_go(its_socket::kept, &next);
        _socket_close_told = told;
    }

    // A backend the program started itself (Huly QB-1389).

    /// Whether the calls that address a connection reach the backend in place: a start returned on it.
    [[nodiscard]] QB_GNU_ALWAYS_INLINE bool
    serves_a_started_backend() const noexcept {
        return _backend_started || handed_over_started();
    }
    /// No start of the endpoint's own returned on the backend in place: whether one of the program's did, before it gave the
    /// backend or since. The backend says it; one that does not is reached, as in 3.3.0. The answer yes is kept. No, once the
    /// transport failed: it is over until a start of the endpoint's own returns; and no, while such a start runs.
    [[nodiscard]] QB_NOINLINE QB_COLD bool
    handed_over_started() const noexcept {
        if (!_backend || !_ask_the_backend || _transport_failed || _starting)
            return false;
        _backend_started = _backend->started().value_or(true);
        return _backend_started;
    }
    /// Whether the endpoint, its state closed, was given since a backend that the program started, whose generation goes on.
    [[nodiscard]] bool
    serves_past_its_close() const noexcept {
        return _ask_the_backend && serves_a_started_backend();
    }
    /// The generation begun on the backend in place ends: closed here, its close told, or its transport failed. One that nobody
    /// started has none.
    QB_NOINLINE QB_COLD void
    its_generation_ended() noexcept {
        if (serves_a_started_backend())
            _ask_the_backend = false; // it says yes from now on, of the start that is over
    }
    /// The backend refused a start of the endpoint's own: one that does not say whether it is started is not, one that says no
    /// may be started by the program later, and one that says yes is as before that start.
    void
    its_start_was_refused() noexcept {
        _backend_started = false;
        if (!_backend)
            return;
        if (const auto started = _backend->started(); !started.value_or(false))
            _ask_the_backend = started.has_value();
    }
    /// A call that addresses a connection, on a backend no start of the endpoint's own returned on: made again once the
    /// backend is known to be started, else nothing -- no connection to act on, and no backend made for it. Out of line, a
    /// tail call with the call's own arguments: the calls on a backend the endpoint started pay nothing for it.
    template <typename Call, typename... Args>
    QB_NOINLINE QB_COLD void
    on_one_handed_over(Call call, Args... args) {
        if (serves_a_started_backend())
            call(*this, args...);
    }
    /// The same of an open: with no started backend, there is no connection to open the stream on. It does not call
    /// `open_stream()` again: one more caller, and g++ no longer compiles that one in line.
    [[nodiscard]] QB_NOINLINE QB_COLD opened_on
    open_on_one_handed_over(std::uint64_t connection_id, qb::io::quic::stream_direction direction) {
        if (!serves_a_started_backend())
            throw std::runtime_error("Cannot open a QUIC stream: no start returned on this endpoint");
        return open_on_the_backend(connection_id, direction);
    }
    /// A server's open on a connection it does not list: refused, unless the program started the backend. The peers that
    /// connected before it gave that backend were told to the program: the backend knows them, and answers, as in 3.3.0.
    [[nodiscard]] QB_NOINLINE QB_COLD opened_on
    open_on_no_listed_peer(std::uint64_t target, qb::io::quic::stream_direction direction) {
        if (target == 0 && !_connected_peers.empty())
            throw std::runtime_error("Cannot open a QUIC stream on connection 0: the server has several peers");
        if (!_ask_the_backend)
            throw std::runtime_error(target == 0 ? "Cannot open a QUIC stream: the server has no connected peer"
                                                 : "Cannot open a QUIC stream on an unknown connection");
        return {target, _backend->open_stream(target, direction)};
    }
    /// `send_stream_data()`, once its caller has read that the backend is started.
    void
    send_to_the_backend(std::uint64_t connection_id, std::uint64_t stream_id, std::span<const std::byte> data, bool fin) {
        bool        ended = false; // the mark of this call
        marked_call call{*this, ended};
        act_on_backend([&] { _backend->send_stream_data(connection_for(connection_id), stream_id, data, fin); });
        // The backend took the data: what fails after it -- its packets' drain, an allocation -- is held
        // (drain_backend()), never thrown as this send's refusal: it goes on from the outermost call -- this send at
        // the top level, once the data is taken; a layer that must tell it apart opens a call_scope around its sends
        // (Huly QB-1283: a FIN that had left was followed by a reset, and HTTP/3 handed out the same
        // bytes again).
        drain_under(call.frame());
        call.finish();
    }
};

/// A door into an endpoint for qb's own tests, declared here and defined by them alone -- a specialisation on a type of
/// the test's own; the product has no definition of it.
template <typename Test>
struct endpoint_test_peer;

} // namespace qb::io::async::quic

#endif // QB_IO_ASYNC_QUIC_ENDPOINT_H_
