/**
 * @file qb/io/async/quic/io_handler.h
 * @brief Logical QUIC stream-session registry.
 */

#ifndef QB_IO_ASYNC_QUIC_IO_HANDLER_H_
#define QB_IO_ASYNC_QUIC_IO_HANDLER_H_
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>
#include <qb/io.h> /* QB_LOG_WARN */
#include <qb/io/async/event/all.h>
#include <qb/io/async/protocol.h> /* no_protocol(): a raw session is never ended by its protocol (Huly QB-1283) */
#include <qb/io/async/teardown.h> /* detail::end_on_handler_exception, detail::log_handler_exception (Huly QB-1283) */
#include <qb/system/container/unordered_map.h>
#include <qb/utility/branch_hints.h> /* QB_NOINLINE, QB_COLD */
#include <qb/utility/part.h>         /* qb::detail::part: a session asked through qb's bases (Huly QB-1284) */
#include <qb/utility/type_traits.h>
#include "events.h"
#include "stream.h" /* detail::session_base: what only the registry knows of a session's stream */

namespace qb::io::async {
template <typename _Derived>
class with_timeout; // io.h: the inactivity timer a session may have (`use<T>::timeout`)
} // namespace qb::io::async

namespace qb::io::async::quic {
template <typename Derived, typename StreamSession>
class server;
template <typename Derived, typename StreamSession>
class connector;
struct stream_key {
    std::uint64_t connection_id = 0;
    std::uint64_t stream_id     = 0;

    [[nodiscard]] friend bool operator==(stream_key const &, stream_key const &) noexcept = default;
};

struct stream_key_hash {
    [[nodiscard]] std::size_t
    operator()(stream_key const &key) const noexcept {
        auto x = key.connection_id + 0x9e3779b97f4a7c15ull;
        x ^= key.stream_id + 0x9e3779b97f4a7c15ull + (x << 6u) + (x >> 2u);
        return static_cast<std::size_t>(x);
    }
};

class endpoint;

namespace detail {
/// The session as the part of it that is qb's QUIC stream session (`quic::client` or, for a session written
/// directly on it, `detail::session_base`, found by `qb::detail::part`): its ids, its input and its output are asked
/// of that base, never of a name looked up in the session's class, which is the program's. A member of its own under one
/// of those names answered in qb's place -- another stream's key, an output that is not the one sent --, hid qb's and
/// left a branch silently skipped, or did not compile: a data member named `connection_id` or `id` (Huly QB-1284). A
/// session type of one's own, built on none of qb's QUIC session bases, is asked itself, and for what 3.3.0's registry
/// asked of it alone: what takes its input (`io_handler::takes_input()`) and what gives its output (`gives_output()`).
inline constexpr auto session_part = qb::detail::part<quic::client, session_base>;

/// Whether a session's class is built on qb's buffered io base, as every session on `quic::client` or `session_base`
/// is: the base that says whether the session is connected or disposed of, why it ended and what its protocol is, and
/// that disposes of it. 3.3.0's registry asked none of it. A class without that base is not asked: an `is_connected()`,
/// an `is_disposed()`, a `disconnect(int)`, a `protocol()` or a `base_io_t` it has is the program's own, whatever it
/// means there -- found by its name, a session the program said was away lost its output and its stream (Huly QB-1284).
template <typename T>
inline constexpr bool has_qbs_state = [] {
    static_assert(qb::detail::complete_class<T>, "qb::detail::part: a class is asked for its bases where it is complete");
    return requires { requires !std::is_void_v<qb::detail::found_part<T, buffered_io>>; };
}();
/// A session as that base: a name looked up through it is the base's own.
inline constexpr auto state_of = qb::detail::part<buffered_io>;

/// Whether an output is one of qb's pipes, and not a class derived from one: a hand-over takes such an output's bytes out
/// of it before their send. Any other output is of a type of the program's own, read in place as in 3.3.0
/// (`io_handler::hand_over_in_place()`).
template <typename Output>
inline constexpr bool is_qbs_pipe = false;
template <typename Unit>
inline constexpr bool is_qbs_pipe<qb::allocator::pipe<Unit>> = true;

/// The class whose frames and calls the registry takes for a class it serves: qb's endpoint for every class derived
/// from it, else the class itself.
template <typename T>
using endpoint_of = std::conditional_t<on_qbs_endpoint<T>, endpoint, T>;

/// Asks whether a class has a handler for `Event`, one that came after 3.3.0, or only handlers that would take anything:
/// those were written for the events their program knew -- a journal of 3.3.0's seven in one template was told the two new
/// ones, or no longer compiled (Huly QB-1284) -- and are not told it. It is no event, and converts to `Event`; the one of
/// `void` converts to nothing. That one, in braces, from which a template deduces nothing, finds a handler of any type that
/// converts -- an `on(std::any const &)`; the other finds that one alone when it is handed bare, or two of equal rank when a
/// handler for `Event` stands beside it. The facades ask with the event itself in braces too: a class with a template and a
/// handler for the event is told it. In braces, what converts to `Event` is the event for g++ and not for clang: never asked.
template <typename Event>
struct no_event {
    operator Event const &() const noexcept;
};
template <>
struct no_event<void> {};

/// How the stream of a session that ended ended (Huly QB-1283): what its later data does, and which close
/// of the stream forgets it (`io_handler::__is_ended_stream__()`). Declared out of the class template so that a
/// specialization keyed by a type a function declares holds an enumeration a probe can name (Huly QB-1284).
enum class ended_stream : std::uint8_t {
    reset,    ///< Reset by this side: both halves shut. What still comes is dropped, and given back, until it closes.
    finished, ///< Ended by its own protocol: our half finished (FIN), or it has none. The peer's half may still send:
              ///< its first data dropped -- given back -- stops it (STOP_SENDING, code 0).
    stopped,  ///< Finished, then stopped: what still comes is dropped, and given back, until it closes.
};

/// What a hand-over left of a stream session (`io_handler::drain_stream_output()`, Huly QB-1283). Out of the class
/// template: a type named in it hides, in a class a program derives from it, the program's own of that name.
enum class stream_end : std::uint8_t {
    open,      ///< It goes on.
    held,      ///< It goes on, with its output: the endpoint has no started backend to give it to. Only of a hand-over to
               ///< qb's endpoint (Huly QB-1389).
    ended,     ///< It had ended, or ended here: it was disposed of here, and the caller resets its stream.
    gone,      ///< It had been disposed of already: nothing was done -- no output, no `on(event::eos)`, no reset.
    delivered, ///< Its own protocol ended it (close_after_deliver(), a framing error: protocol_error): its output
               ///< delivered, told `on(event::eos)`, disposed of here, and the caller finishes its stream (FIN) --
               ///< when the stream has a half of ours: a peer-initiated unidirectional one has none.
};
} // namespace detail

/**
 * QUIC stream sessions are logical sessions, not movable kernel transports.
 *
 * A TCP session owns one socket and can be extracted/moved to another
 * io_handler. A QUIC connection owns one UDP fd, shared congestion state,
 * ACK/loss recovery, TLS state, timers and connection IDs for all streams;
 * moving a single stream to another VirtualCore would split that state.
 *
 * In qb-core deployments, keep this handler on the VirtualCore that owns
 * the QUIC endpoint. Delegate CPU-heavy or domain work to other actors via
 * normal QB events containing connection/stream IDs and payloads, then send
 * responses back to the owner actor to write on the stream.
 *
 * The handling the `server` and `connector` facades share -- the stream_data and stream_closed dispatches, the
 * hand-over, flush and finish, the refusal of a session the application opens -- lives here once, as protected
 * members that take the facade's endpoint and its role (Huly QB-1283).
 */
template <typename Derived, typename StreamSession>
class io_handler {
public:
    using IOSession     = StreamSession;
    using session_map_t = qb::unordered_map<stream_key, std::shared_ptr<StreamSession>, stream_key_hash>;

private:
    session_map_t _sessions;
    std::size_t   _max_stream_sessions = 0;

public:
    io_handler()                              = default;
    io_handler(io_handler const &)            = delete; // and no move: a copy deleted, a destructor declared
    io_handler &operator=(io_handler const &) = delete;
    ~io_handler() {
        qb_registry_::end_(*this); // its sessions let go while every member lives, nothing taken in after (Huly QB-1284)
    }

    /// The table itself. A session kept past the registry's end by its owner taken from here ends with the registry
    /// (`ends_with_the_registry()`); one the program takes out of the table itself is the program's: disposed of after
    /// the registry's end, it reads its server.
    [[nodiscard]] session_map_t &
    sessions() noexcept {
        qb_registry_::hands_out(*this);
        return _sessions;
    }
    [[nodiscard]] session_map_t const &
    sessions() const noexcept {
        qb_registry_::hands_out(*this);
        return _sessions;
    }
    [[nodiscard]] std::size_t
    session_count() const noexcept {
        return _sessions.size();
    }
    /// How many sessions the registry let go while their stream's sending half was ours, and still keeps to tell
    /// (`unregisterSession()`, a close of one half; Huly QB-1283). A diagnostic: it returns to 0 as their
    /// streams close whole.
    [[nodiscard]] std::size_t
    __taken_out_count__() const noexcept {
        return qb_registry_._taken_out.size();
    }
    [[nodiscard]] std::size_t
    max_sessions() const noexcept {
        return _max_stream_sessions;
    }

    void
    set_max_sessions(std::size_t max) noexcept {
        _max_stream_sessions = max;
    }
    /// By stream id alone: connection 0's session, else the only one of that id: every session read -- name the connection.
    [[nodiscard]] StreamSession *
    session(std::uint64_t stream_id) noexcept {
        if (auto *exact = session(0, stream_id))
            return exact;
        StreamSession *match = nullptr;
        for (auto &entry : _sessions) {
            if (entry.first.stream_id != stream_id)
                continue;
            if (match)
                return nullptr;
            match = entry.second.get();
        }
        return match;
    }

    [[nodiscard]] StreamSession *
    session(std::uint64_t connection_id, std::uint64_t stream_id) noexcept {
        auto it = _sessions.find({connection_id, stream_id});
        return it == _sessions.end() ? nullptr : it->second.get();
    }
    /// By stream id alone: connection 0's session, else the only one of that id: every session read -- name the connection.
    [[nodiscard]] StreamSession const *
    session(std::uint64_t stream_id) const noexcept {
        if (auto const *exact = session(0, stream_id))
            return exact;
        StreamSession const *match = nullptr;
        for (auto const &entry : _sessions) {
            if (entry.first.stream_id != stream_id)
                continue;
            if (match)
                return nullptr;
            match = entry.second.get();
        }
        return match;
    }

    [[nodiscard]] StreamSession const *
    session(std::uint64_t connection_id, std::uint64_t stream_id) const noexcept {
        auto it = _sessions.find({connection_id, stream_id});
        return it == _sessions.end() ? nullptr : it->second.get();
    }
    /// An owner of the session, which may be kept past the server's destruction. A session the server still held ended there
    /// without a word: it is not connected, and keeps nothing it is given to publish. Of any session kept past it, neither
    /// `disconnect()` nor `dispose()` runs a handler or reads the server; `server()` names an object that is gone.
    /// By stream id alone: connection 0's session, else the only one of that id: every session read -- name the connection.
    [[nodiscard]] std::shared_ptr<StreamSession>
    session_handle(std::uint64_t stream_id) noexcept {
        qb_registry_::hands_out(*this);
        return qb_registry_::owner_of(*this, stream_id);
    }

    [[nodiscard]] std::shared_ptr<StreamSession>
    session_handle(std::uint64_t connection_id, std::uint64_t stream_id) noexcept {
        qb_registry_::hands_out(*this);
        return qb_registry_::owner_of(*this, connection_id, stream_id);
    }
    /// By stream id alone: connection 0's session, else the only one of that id: every session read -- name the connection.
    [[nodiscard]] std::shared_ptr<const StreamSession>
    session_handle(std::uint64_t stream_id) const noexcept {
        qb_registry_::hands_out(*this);
        return qb_registry_::owner_of(*this, stream_id);
    }

    [[nodiscard]] std::shared_ptr<const StreamSession>
    session_handle(std::uint64_t connection_id, std::uint64_t stream_id) const noexcept {
        qb_registry_::hands_out(*this);
        return qb_registry_::owner_of(*this, connection_id, stream_id);
    }

    [[nodiscard]] StreamSession *
    registerSession(std::uint64_t stream_id) {
        return registerSession(0, stream_id);
    }

    [[nodiscard]] StreamSession *
    registerSession(std::uint64_t connection_id, std::uint64_t stream_id) {
        return qb_registry_::template register_<false>(*this, connection_id, stream_id);
    }

    [[nodiscard]] StreamSession *
    register_stream_session(std::uint64_t stream_id) {
        return registerSession(stream_id);
    }

    [[nodiscard]] StreamSession *
    register_stream_session(std::uint64_t connection_id, std::uint64_t stream_id) {
        return registerSession(connection_id, stream_id);
    }

    void
    unregisterSession(std::uint64_t stream_id) {
        unregisterSession(0, stream_id);
    }

    /// Takes the session out of the registry. One of qb's own base whose stream goes on is still told when nothing of
    /// its stream is ours any more (`_taken_out`): it closed whole, its connection's sessions were
    /// cleared, or the registry admitted another session for it; and the stream it leaves unended -- dropped by its
    /// holder, or at once when nobody else holds it -- is settled after the endpoint's next drain.
    void
    unregisterSession(std::uint64_t connection_id, std::uint64_t stream_id) {
        // A session let go is released under a frame of its own (let_go(), Huly QB-1284): its destructor is the program's.
        const auto at = _sessions.find({connection_id, stream_id});
        if (at == _sessions.end())
            return;
        if constexpr (detail::forwards_disconnection<Derived, io_handler>) {
            // An empty pin means the caller had already lost its key before the callback.
            auto const *caller = qb_registry_._disposing;
            if (caller && caller->connection_id == connection_id && caller->stream_id == stream_id && caller->keep.get() != at->second.get())
                return;
        }
        if constexpr (qb_registry_::tracks_stream()) {
            // Whoever holds it: a count of its owners counted qb's own frames (a read, a hand-over), and one taken out
            // by its own handler was kept while the same call from elsewhere let the next data admit a second session
            // mid-stream.
            if (!qb_registry_._ending && !qb_registry_::stream_gone(*at->second)
                && !qb_registry_::disposed(*at->second)) // none kept by a registry that ends
                qb_registry_::remember_taken_out(*this, at->first, at->second, true, qb_registry_::unread_of(*this, *at->second));
        }
        qb_registry_::let_go(*this, at);
    }

    void
    disconnected(std::uint64_t stream_id) {
        unregisterSession(stream_id);
    }

    void
    disconnected(std::uint64_t connection_id, std::uint64_t stream_id) {
        unregisterSession(connection_id, stream_id);
    }

    /// What a server-associated session's `dispose()` calls: the registry forgets that session -- it alone, through the
    /// facade's id form (an override of it still runs). What the registry holds under its key may be another session by
    /// then: a reconnected connector's stream ids start again, and the id forms erased the new connection's live
    /// session, its pointer left dangling. A facade that hides this overload receives the ids directly.
    /// Both paths check the caller again if the facade forwards the ids after replacing the session. On both, an override
    /// that throws is contained and logged, and the registry forgets the session itself (Huly QB-1352).
    void
    disconnected(StreamSession &session) {
        std::uint64_t connection_id = 0; // a type with no QUIC ids is the id forms' connection 0
        if constexpr (requires { detail::session_part(session).connection_id(); })
            connection_id = detail::session_part(session).connection_id();
        const stream_key key{connection_id, detail::session_part(session).id()};
        if constexpr (qb_registry_::tracks_stream()) {
            // Disposed of outside its end -- its end marks its stream first --, its stream still ours: settled as a
            // session that left it unended, after the endpoint's next drain.
            if (!qb_registry_::stream_gone(session) && !__is_ended_stream__(key.connection_id, key.stream_id)) [[unlikely]]
                qb_registry_::disposed_unended(*this, key, session);
            else
                qb_registry_::forget_taken_out(*this, key, std::addressof(session));
        } else
            qb_registry_::forget_taken_out(*this, key, std::addressof(session));
        if (const auto at = _sessions.find(key); at != _sessions.end() && at->second.get() == std::addressof(session)) {
            // tell_disconnected calls the facade's, or an override of the program's: under a frame (Huly QB-1284)
            if constexpr (detail::forwards_disconnection<Derived, io_handler>) {
                detail::disposal<io_handler> caller{*this, std::addressof(session), key.connection_id, key.stream_id};
                try {
                    qb_registry_::tell_disconnected(*this, key);
                } catch (...) {
                    qb_registry_::let_go_of_the_disposed(caller);
                }
            } else
                qb_registry_::tell_disconnected(*this, key);
        }
    }

    void
    clearSessions() noexcept {
        qb_registry_::cleared_under_a_making_(*this, nullptr);
        for (auto &[key, session] : _sessions)
            qb_registry_::set_stream_gone(*session); // one the application still holds: nothing of its stream is ours any more
        for (auto &[key, taken] : qb_registry_._taken_out) {
            if (const auto session = taken.session.lock()) {
                qb_registry_::set_stream_gone(*session);
                qb_registry_::untrack_notice(*this, *session);
            }
        }
        qb_registry_::let_go_every_session(*this);
    }

    void
    clearSessions(std::uint64_t connection_id) noexcept {
        qb_registry_::cleared_under_a_making_(*this, &connection_id);
        // Each session let go is released under a frame of its own (let_go(), Huly QB-1284): its destructor is the program's.
        // It walks the table, as 3.3.0's did (let_go_in_place_()), or, in a table of `indexed_from_slots` slots and more,
        // reads its own streams' entries by an index the closes of such a table make and keep (close_in_a_large_table_()).
        // A release runs the session's destructor -- the program's code --, which may take out or admit any session: no
        // place in a table is held across one. A session a destructor admits under the connection outlives the close, and
        // the next one lets it go; where the list of what is left gets no memory, it may go here in the place of another.
        if (_sessions.bucket_count() >= qb_registry_::indexed_from_slots && qb_registry_::close_in_a_large_table_(*this, connection_id))
            [[unlikely]]
            return;
        qb_registry_::let_go_in_place_(*this, connection_id);
        if (!qb_registry_._ended_streams.empty() || (qb_registry_::tracks_stream() && !qb_registry_._taken_out.empty())) [[unlikely]]
            qb_registry_::clear_walked_entries_(*this, connection_id);
    }

    /// Whether the stream's session ended and the stream is still remembered as ended: its data is dropped
    /// (`_ended_streams`).
    [[nodiscard]] bool
    __is_ended_stream__(std::uint64_t connection_id, std::uint64_t stream_id) const noexcept {
        return !qb_registry_._ended_streams.empty()
               && qb_registry_._ended_streams.find({connection_id, stream_id}) != qb_registry_._ended_streams.end();
    }

protected:
    /// The streams that sessions taken out of the registry left unended -- destroyed by their holder, disposed of
    /// outside their end -- settled (`settle_taken_out()`). qb's facades call it after each drain of their endpoint
    /// (`event::drained`); a facade of one's own calls it after its own (Huly QB-1283).
    template <typename Endpoint>
    QB_GNU_ALWAYS_INLINE void
    __settle_taken_out_streams__(Endpoint &ep, bool server_role) {
        qb_registry_::settle_taken_out(*this, ep, server_role);
    }

    /// A facade is about to tell its program an event, or to change what the registry holds.
    QB_GNU_ALWAYS_INLINE void
    __tells__() noexcept {
        if constexpr (qb_registry_::told_last())
            if (qb_registry_._in_eos) [[unlikely]]
                qb_registry_::keep_handed_over(*this);
    }

    [[nodiscard]] StreamSession *
    ensure_stream_session(std::uint64_t stream_id) {
        return registerSession(0, stream_id);
    }

    [[nodiscard]] StreamSession *
    ensure_stream_session(std::uint64_t connection_id, std::uint64_t stream_id) {
        return registerSession(connection_id, stream_id);
    }

    bool
    feed_stream_data(event::stream_data const &ev) {
        return feed_stream_data(ev, [](std::uint64_t, std::uint64_t, std::uint64_t) {});
    }

    /**
     * @brief Feeds the stream's session, admitted first; what the session consumed is given back through `credit`.
     * @return Whether the session took the data and goes on to its hand-over. False folds five outcomes: the stream had
     *         ended, or is a session's the application took out of the registry -- its data dropped, given back through
     *         `credit` --, the admission was refused or the session ended here -- the stream is to be reset --, or it was
     *         disposed of: by a hand-over its handler ran, or after its handler registered another session for its stream.
     * @details One bool cannot tell "reset it" from "already reset, or finished": the shipped facades, and a custom one,
     *          call `__admit_stream_data__()`, which acts on each outcome and hands the session's output over. The session's
     *          code and `credit` run under frames of the endpoint, as every path of the facade's (Huly QB-1284).
     */
    template <typename Credit>
    bool
    feed_stream_data(event::stream_data const &ev, Credit &&credit) {
        auto          framed = qb_registry_::framed_call(*this, credit); // the program's own: each call under a frame of the endpoint
        std::uint64_t later  = 0;
        const typename qb_registry_::fed how =
            qb_registry_::feed_session(*this, ev, nullptr, framed, later, typename qb_registry_::no_transport{});
        if (later > 0)
            framed(ev.connection_id, ev.id, later); // no endpoint, no reset: given back at once
        return how == qb_registry_::fed::taken;
    }

    /// 3.3.0's form, which answered nothing: what it answers may go unread, as there.
    template <typename Send>
    detail::stream_end
    drain_stream_output(StreamSession &session, Send &&send) {
        return drain_stream_output(session, std::forward<Send>(send), [](std::uint64_t, std::uint64_t, std::uint64_t) {});
    }

    /**
     * @brief Hands the session's output to `send`, then tells it `on(event::eos)`.
     * @details A session that has ended -- a `disconnect()`, a size guard, a handler that threw (`handler_error`, Huly
     *          QB-1283), its `on(event::eos)` here included -- is disposed of (`on(event::disconnected)` reads the
     *          reason) and its stream is to be reset: what it still had queued is dropped, as an abort drops it -- a
     *          reset discards it anyway -- and it is not told `on(event::eos)` -- `io<>` never tells an abort
     *          either --, ended so under a `send` too. A session its own protocol ended is delivered: its output handed
     *          over, told `on(event::eos)`, disposed of, its stream to be finished; an `on(event::eos)` that throws there
     *          ends it with `handler_error`, its stream reset -- the protocol_error qb-io set is not the handler's reason.
     *          A session already in its `on(event::eos)` -- a finish of itself from there -- is not
     *          told again (it recursed). A session disposed of is left alone: nothing leaves, nothing is told
     *          twice. A session of a type of one's own, on no io base of qb's, has no end the registry knows of:
     *          its output is handed over and it is told `on(event::eos)`, as in 3.3.0. What the input of a session
     *          that ends here still held is given back (`credit`): it was received. Nothing is sent of a session
     *          whose stream is gone or whose FIN went out: what its output holds is dropped, for every facade. A
     *          hand-over of the same session that a handler under a send makes sends no byte again: a chunk leaves
     *          a pipe before its send, an output of a type of one's own is read in place, what was sent kept count of.
     *
     *          Called outside the facades -- a custom one, outside a dispatch --, it runs under a `call_scope` of the
     *          endpoint that `send` writes to, as `__flush_session__()` does: with none, the send is the
     *          endpoint's outermost call, and what a handler under it throws leaves the send, read as the backend's
     *          refusal -- the session ends (`buffer_overflow`) for another handler's throw.
     */
    template <typename Send, typename Credit>
    [[nodiscard]] detail::stream_end
    drain_stream_output(StreamSession &session, Send &&send, Credit &&credit) {
        constexpr bool ends = detail::has_qbs_state<StreamSession>;
        if constexpr (ends) {
            if (!detail::state_of(session).is_connected() || qb_registry_::disposed(session)) [[unlikely]] {
                if (qb_registry_::disposed(session)) // nothing of it leaves
                    return detail::stream_end::gone;
                if (!qb_registry_::ended_by_its_protocol(session)) {
                    qb_registry_::end_session(*this, session, detail::ended_stream::reset, credit);
                    return detail::stream_end::ended;
                }
                // Its protocol ended it: what it published is delivered below, then its stream finished.
            }
        }
        [[maybe_unused]] bool aborted = false; // ended under a send, not by its protocol: as if it had before (Huly QB-1419)
        if constexpr (qb_registry_::gives_a_pipe()) {
            while (detail::session_part(session).pendingWrite() > 0) {
                if (qb_registry_::nobody_takes_it(send)) [[unlikely]]
                    return detail::stream_end::held;
                // The chunk leaves the output before its send: a hand-over of this session that a
                // handler under the send makes -- a flush or a finish of it from the close or the ack its drain
                // delivers -- finds the output without it; it went out twice, and this loop's free_front() then passed
                // the end of an output the inner hand-over had reset (a heap overflow at reorder()). The send copies
                // the bytes, and the buffer goes back when nothing was written meanwhile (no allocation per chunk): the
                // loop goes on with what is written after alone.
                auto &out   = detail::session_part(session).out();
                auto  chunk = std::move(out);
                out.reset();
                const auto size = chunk.size();
                // Nothing of a stream that is gone leaves, nor what was written after its FIN -- `operator<<` and the
                // io base's variadic `publish()` of a type of one's own write past a refusal -- dropped here, for every
                // facade, and not counted as written.
                if (!qb_registry_::stream_gone(session) && !qb_registry_::fin_already_sent(*this, session)) [[likely]] {
                    try {
                        // Under a frame of the endpoint: a facade of one's own hands its own send in (Huly QB-1284).
                        qb_registry_::send_under_a_frame(*this, send, session,
                                                         std::span<const std::byte>(reinterpret_cast<const std::byte *>(chunk.begin()), size));
                    } catch (...) {
                        // The backend refused the chunk -- its own failure: a handler's is held by the call around the
                        // send. Going on, the stream had a hole where the chunk was, what follows read in its place:
                        // the session ends (buffer_overflow), settled where it was refused -- disposed of, its stream
                        // reset (refused_send_ends()).
                        if constexpr (detail::has_qbs_state<StreamSession>)
                            qb_registry_::end_on_refused_send(session);
                        else
                            qb_registry_::takes_back(out, chunk); // one of one's own does not end here: its output is its, as in 3.3.0
                        throw;
                    }
                    if constexpr (requires(StreamSession &s) { detail::session_part(s).account_written(size); })
                        detail::session_part(session).account_written(size);
                    if (qb_registry_::ended_under_its_send(session)) [[unlikely]] {
                        aborted = true;
                        break;
                    }
                }
                if (out.empty()) [[likely]] {
                    chunk.reset();
                    out = std::move(chunk);
                } else if (qb_registry_::disposed(session)) [[unlikely]]
                    break; // disposed of under its send: nothing more of it leaves
            }
        } else if constexpr (qb_registry_::gives_output()) {
            if (detail::session_part(session).pendingWrite() > 0) {
                if (qb_registry_::nobody_takes_it(send)) [[unlikely]]
                    return detail::stream_end::held;
                qb_registry_::hand_over_in_place(*this, session, send);
            }
            aborted = qb_registry_::ended_under_its_send(session);
        }
        if constexpr (qb_registry_::gives_output() && qb::has_on<StreamSession, qb::io::async::event::eos>) {
            // Not to a session a hand-over under one of its sends disposed of: on(eos) after on(disconnected).
            // Not again to one in its on(eos) (it recursed).
            if (!aborted && !qb_registry_::in_its_eos(*this, session) && !qb_registry_::disposed(session)) [[likely]]
                qb_registry_::tell_eos(*this, session);
        }
        if constexpr (ends) {
            // Disposed of by a nested hand-over its on(event::eos) ran (a finish_stream_session() on itself): that one
            // ended its stream already, and it is not ended twice.
            if (qb_registry_::disposed(session)) [[unlikely]]
                return detail::stream_end::gone;
            if (qb_registry_::ended_by_its_protocol(session)) [[unlikely]] {
                // close_after_deliver() -- or a framing error -- disabled its protocol: its output delivered, it ends
                // (protocol_error, as buffered_io ends it with nothing left to deliver) and its stream is finished, as
                // io<>'s write pass closes a connection once its output is flushed. No in-handler
                // "deliver, then end" was left on a QUIC stream: disconnect() aborts. Its FIN owed and no started backend to
                // send it to, it goes on, for a flush or a finish once there is one.
                if constexpr (qb_registry_::template asks_its_backend<std::remove_cvref_t<Send>>::value)
                    if (qb_registry_::nobody_takes_its_fin(*this, session, send.ep))
                        return detail::stream_end::held;
                detail::state_of(session).disconnect(static_cast<int>(qb::io::async::event::disconnect_reason::protocol_error));
                qb_registry_::end_session(*this, session, detail::ended_stream::finished, credit);
                return detail::stream_end::delivered;
            }
            if (!detail::state_of(session).is_connected()) [[unlikely]] { // ended by its on(event::eos), or under a send: an abort, reset
                qb_registry_::end_session(*this, session, detail::ended_stream::reset, credit);
                return detail::stream_end::ended;
            }
        }
        return detail::stream_end::open;
    }

    // What the `server` and `connector` facades share (Huly QB-1283): one copy, given the facade's endpoint and its role --
    // which half of a stream is ours. Every call of the endpoint below opens no scope of its own when one of these is
    // called under a dispatch or a call: what a handler throws goes on from the outermost. Their names are reserved:
    // any other hides, in a class derived from this one, the function or the type of that name in the program's namespace.

    /// `ensure_stream_session()` for a stream the peer started, told by the endpoint's drain.
    void
    __start_session__(std::uint64_t connection_id, std::uint64_t stream_id) {
        static_cast<void>(qb_registry_::template register_<true>(*this, connection_id, stream_id));
    }

    /**
     * @brief The session of a stream the application opened (`open_*_stream_session()`), registered -- or refused: the
     *        cap, a session that could not be made or whose constructor ended its stream, a creation hook that removed it
     *        or threw.
     * @details A refused stream is not left open, its id known to nobody: unless it closed already, it is reset with code `1`, and
     *          remembered as ended -- as the data path's refusal is, by its admission -- before the reset, whose own close
     *          forgets it. One call of the endpoint: what a handler under it throws -- under a send the creation hook
     *          makes, under the refusal's reset -- goes on once the registration is done, never from inside the hook,
     *          where it would refuse a session for what another handler threw.
     */
    template <typename Endpoint>
    [[nodiscard]] StreamSession *
    __open_stream_session__(Endpoint &ep, std::uint64_t connection_id, std::uint64_t stream_id) {
        auto                                                          call = qb_registry_::call_on(ep);
        const typename qb_registry_::template its_transport<Endpoint> here{ep, qb_registry_::epoch_of(ep)};
        const auto [session, resets] = qb_registry_::admit_opened(*this, connection_id, stream_id, here);
        // Not when its creation hook ended the transport it began on: connection 0 may be another one now, whose stream
        // of the same id this reset would end.
        if (resets && here()) [[unlikely]]
            ep.reset_stream(connection_id, stream_id, 1);
        call.finish();
        return session;
    }

    /// `flush_stream_session(StreamSession &)`: the output handed over. @return Whether the session goes on: false when
    /// it had ended -- its stream reset --, its protocol ended it -- delivered, its stream finished --, it had been
    /// disposed of already, or its stream is gone -- a close its send delivered forgot it, or it was
    /// forgotten before; false too with something to send, the FIN its protocol owes included, and no started backend
    /// to take it: the session keeps it.
    /// A session the application took out of the registry goes on while its stream
    /// does, whoever unregistered it -- also a handler under its own send. The session is held from the
    /// first thing told under its hand-over.
    template <typename Endpoint>
    [[nodiscard]] QB_GNU_ALWAYS_INLINE bool
    __flush_session__(Endpoint &ep, StreamSession &session, bool server_role) {
        if constexpr (qb_registry_::template tells_last<Endpoint>()) {
            if (qb_registry_::only_gives(session)) [[likely]]
                return qb_registry_::flush_then_tell(*this, ep, session);
        }
        return qb_registry_::flush_kept(*this, ep, session, qb_registry_::held(*this, session), server_role);
    }

    /// `finish_stream_session(StreamSession &)`: the output handed over, then the stream finished (FIN). @return
    /// Whether a FIN was sent for it in this call -- by this finish, by the hand-over of a session its protocol ended,
    /// or by a finish its `on(event::eos)` made of itself: false for a session that had ended (its stream reset) or
    /// been disposed of, one whose stream is gone (no FIN on a stream that closed), one
    /// finished already, a stream with no half of ours, and an endpoint with no
    /// started backend. One FIN, whoever sends it: it is counted
    /// before it is sent, so that a finish of the same session a handler under that send makes sends
    /// none.
    template <typename Endpoint>
    [[nodiscard]] QB_GNU_ALWAYS_INLINE bool
    __finish_session__(Endpoint &ep, StreamSession &session, bool server_role) {
        if constexpr (qb_registry_::template tells_last<Endpoint>()) {
            if (qb_registry_::only_gives(session) && qb_registry_::halves_of(detail::session_part(session).id(), server_role).send) [[likely]]
                return qb_registry_::finish_then_tell(*this, ep, session);
        }
        return qb_registry_::finish_kept(*this, ep, session, qb_registry_::held(*this, session), server_role);
    }

    /**
     * @brief The stream_data dispatch: the data fed to its stream's session, then the session's output handed over.
     * @return Whether the endpoint's own `on(event::stream_data)` is told: not for data its session refused, ended on,
     *         or that came for a stream whose session had ended -- the same stream, one rule.
     * @details A stream whose session ended is remembered (`ended_stream`): what still comes for it is dropped -- never
     *          fed to a new session, never reset again -- and given back to the peer's credit: it was received, and
     *          never given back it shrank the connection's window. A `finished` stream is stopped
     *          (STOP_SENDING, code 0) at its first such data that does not end the peer's half, so that the stream can
     *          close and its slot come back. Data no session took -- an admission refused (the cap, a session that
     *          could not be made, a creation hook), the read bound -- is given back too, and its stream reset with
     *          code 1. One call of the endpoint: a facade of one's own may call it outside a dispatch, and a handler's exception then goes on
     *          once the hand-over has released the bytes it sent, and given back what it owed.
     */
    template <typename Endpoint>
    [[nodiscard]] bool
    __admit_stream_data__(Endpoint &ep, event::stream_data const &ev, bool server_role) {
        // Under a call of the endpoint -- the dispatch of a drain, every data event the facades are told -- a call of its
        // own would be no outermost one: that call lets go what a handler held, and the program's code under this one
        // runs under frames of its own, each read as that code returns.
        if constexpr (detail::on_qbs_endpoint<Endpoint>) {
            if (qb_registry_::a_call_is_open(ep)) [[likely]]
                return qb_registry_::admit_in_call(*this, ep, ev, server_role);
            return qb_registry_::admit_outside_a_call(*this, ep, ev, server_role);
        } else {
            auto       call = qb_registry_::call_on(ep);
            const bool told = qb_registry_::admit_in_call(*this, ep, ev, server_role);
            call.finish();
            return told;
        }
    }

    /**
     * @brief The stream_closed dispatch: the stream's session, if one is still registered, is forgotten -- and its end,
     *        once our side no longer reads the stream.
     * @details A close that shuts our reading (`reset`: ours, or the peer's of its own half; `stop_sending`: ours), or
     *          the stream's full close (`finished`), forgets an ended stream: by then the backend has delivered what it
     *          had queued for it (FIFO), and delivers nothing more. A half close of a `finished` stream reported as
     *          `stop_sending` -- natively our own stop's report: ngtcp2 reports the peer's STOP_SENDING by no event
     *          before the whole close -- stops our read first; it is remembered until that stop's close.
     *          Never at the session's disposal: a server-associated session hands
     *          itself back to its server there (`disconnected()`, `unregisterSession()`), while its stream may still
     *          bring what the backend had queued for it. A session still going on is forgotten with what its input
     *          holds given back -- it was received, and no one will read it: ngtcp2 credits only what it never
     *          delivered -- and told, for whoever still holds it, that its stream is gone when the
     *          stream closed whole: nothing of it is reset or finished after. A close of one half leaves our
     *          sending half to that holder, and the session is kept to be told of the whole close. One
     *          that ended gave its input back at its end (`end_session()`). Direct disposal alone returns no credit.
     *          An active read gives back the whole of what it was handed (`feed_session()`).
     *          One call of the endpoint, as `__admit_stream_data__()`.
     */
    template <typename Endpoint>
    void
    __forget_stream__(Endpoint &ep, event::stream_closed const &ev, bool server_role) {
        auto call = qb_registry_::call_on(ep);
        qb_registry_::forget_in_call(*this, ep, ev, server_role);
        call.finish();
    }

private:
    /// Everything else the registry keeps and does, behind one name. A name declared in the registry takes part in the name
    /// lookup of every class derived from it, whatever its access: one the program's class, or another of its bases, uses for
    /// itself is hidden or made ambiguous by it. `qb_registry_` is reserved for qb: a program declares no such name.
    struct qb_registry_;
    struct qb_registry_ qb_registry_; // its functions take the registry they are asked of

    friend struct detail::disposal<io_handler>;

    template <typename>
    friend struct io_handler_test_peer;

    template <typename, typename, typename>
    friend class endpoint_with_sessions; // ends the registry from its own destructor
    template <typename>
    friend class qb::io::async::buffered_io; // a session's dispose() asks whether the registry ends, and whether it has ended
};

/// What a registry keeps and does for itself (`io_handler::qb_registry_`). Each function takes the registry first.
template <typename Derived, typename StreamSession>
struct io_handler<Derived, StreamSession>::qb_registry_ {
    using ended_stream = detail::ended_stream;
    using ended_map_t  = qb::unordered_map<stream_key, ended_stream, stream_key_hash>;
    // The streams whose session ended (Huly QB-1283), and how: refused until our side no longer reads
    // them or they close (__forget_stream__(), clearSessions()). An event the backend had already queued for such a stream
    // reached the session it had ended -- reset again, or handed to the endpoint's own on(stream_data) -- or, its
    // session forgotten, a new session admitted mid-stream.
    ended_map_t _ended_streams;
    // The sessions being told on(event::eos), innermost first: a hand-over their on(eos) runs -- a finish of
    // themselves -- does not tell them again (it recursed without end).
    struct eos_frame {
        StreamSession const *session;
        eos_frame           *prev;
    };
    eos_frame *_in_eos = nullptr;
    // The hand-over of a session with no on(eos) to tell, which gives all it gives, then tells: there while it drains with
    // nothing told yet, alone. Its session is not read again before something is told; the first thing told finds it
    // here and takes the registry's owner of it (`keep_handed_over()`), its `session` null from there.
    struct handed_over : eos_frame {
        union {
            std::shared_ptr<StreamSession> owner; ///< made by the first thing told, the drain's scope's to end
        };

        explicit handed_over(StreamSession const &given) noexcept
            : eos_frame{std::addressof(given), nullptr} {}
        handed_over(handed_over const &)            = delete;
        handed_over &operator=(handed_over const &) = delete;
        ~handed_over() {}
    };
    // A send of an output read in place (`hand_over_in_place()`), among them, its `session` null: `sending` is the session it
    // is of, `given` how much of the output's front its sends were given.
    struct send_frame : eos_frame {
        StreamSession const *sending;
        std::size_t          given;
    };
    // The sessions reads are feeding (`feed_session()`), innermost first: what a session's input holds is its read's to
    // give back, also when a hand-over its handler runs disposes of it in the middle of the read.
    // `forgotten`: its stream closed in the middle of that read, and __forget_stream__() left what its input holds to the
    // read, which gives back the whole of what it was handed -- the frames it consumes after the close are counted
    // once. A stack, not one session: a handler of one session that feeds another (a facade of one's own) left the
    // outer read's input to be given back at its close and again by that read.
    struct opened_stream {
        stream_key key;
        bool       cleared = false; ///< its connection's sessions were cleared under the making of its session
    };
    struct feed_frame {
        StreamSession const *session;
        bool                 forgotten;
        feed_frame          *prev;
        opened_stream       *opening = nullptr; ///< no read, `session` nullptr: a session is made for that stream (admit_new_session())
    };
    feed_frame *_feeding = nullptr;
    // The sessions the application took out of the registry (`unregisterSession()`) while their stream went on, held
    // weakly -- they are the application's -- and each told, as the registry's own are, when nothing of its stream is
    // ours any more: it closed whole, its connection's sessions were cleared, or the registry admitted another session
    // for it. One taken out was told nothing: it took output for a stream that had closed and reset it again, and its
    // end marked the stream of the session admitted after it. Only a session of qb's own base is kept:
    // a type of one's own carries no stream state to tell.
    struct taken_out {
        std::weak_ptr<StreamSession> session;
        bool                         input_owed;           ///< its input not given back yet: at its end, or its stream's close
        std::size_t                  unread       = 0;     ///< what its input held when last seen: given back if it dies unended
        bool                         fin_went     = false; ///< its FIN left: a stream it leaves is finished, never reset
        bool                         read_stopped = false; ///< its stream's read stopped, at the first data that came for it
        bool                         disposed     = false; ///< disposed of outside its end (a direct `dispose()`): to settle
    };
    using taken_out_map_t = qb::unordered_map<stream_key, taken_out, stream_key_hash>;
    taken_out_map_t _taken_out;
    // How many taken-out sessions left their streams unended since the last settlement: counted by a session's
    // destruction (`session_base::_taken_out_notice`) and by a disposal outside its end; read by settle_taken_out()
    // after each drain of the facade's endpoint (`event::drained`). Created at the first take-out
    // (atomic -- a session is still destroyed on its loop's thread only, as every session). The first of two counts: the
    // second is read by nobody. A session let go that is not counted any more points there: its notice says whether the
    // registry still is (`outlived()`).
    std::shared_ptr<std::atomic<std::size_t>> _taken_out_deaths;
    // The finishes on the stack (`__finish_session__()`), innermost first, each told when its session's FIN went out: a
    // finish of itself its on(eos) made sent one, and the finish around it a second.
    struct finish_frame {
        StreamSession const *session;
        bool                 fin_sent;
        finish_frame        *prev;
    };
    finish_frame *_finishing = nullptr;

    /// The halves of a stream this side has: both for a bidirectional stream, the sending one for a unidirectional
    /// stream it opened, the reading one for a unidirectional stream its peer opened.
    struct stream_halves {
        bool send = true;
        bool read = true;
    };

    [[nodiscard]] static constexpr stream_halves
    halves_of(std::uint64_t stream_id, bool server_role) noexcept {
        if ((stream_id & 0x2u) == 0)
            return {true, true};
        const bool local = ((stream_id & 0x1u) != 0) == server_role; // a server opens the odd ids
        return {local, !local};
    }
    /// `__flush_session__()` with the session's owner in hand, kept across the hand-over: by reference the registry's, by
    /// identifiers the one they found (`flush_found()`).
    template <typename Endpoint>
    [[nodiscard]] static bool
    flush_kept(io_handler &self, Endpoint &ep, StreamSession &session, std::shared_ptr<StreamSession> const &keep_alive, bool server_role) {
        auto call = call_on(ep); // the sends under it release their bytes before anything goes on
        // In full: a flush is asked for a session that published.
        const bool goes_on =
            hand_over_what_it_holds(self, ep, session, server_role) == detail::stream_end::open && stream_goes_on(self, session, keep_alive);
        call.finish();
        return goes_on;
    }

    /// `__finish_session__()`, the same.
    template <typename Endpoint>
    [[nodiscard]] static bool
    finish_kept(io_handler &self, Endpoint &ep, StreamSession &session, std::shared_ptr<StreamSession> const &keep_alive, bool server_role) {
        auto                  call          = call_on(ep);
        const auto            epoch         = epoch_of(ep); // no FIN on a connection a handler under it opened
        const auto            connection_id = detail::session_part(session).connection_id();
        const auto            stream_id     = detail::session_part(session).id();
        const bool            ours          = halves_of(stream_id, server_role).send;
        finish_frame          frame{std::addressof(session), false, self.qb_registry_._finishing};
        const finishing_scope finishing{self, frame}; // _finishing put back on every way out
        if (hand_over_what_it_holds(self, ep, session, server_role) == detail::stream_end::open && ours && !frame.fin_sent
            && !fin_already_sent(self, session) && stream_goes_on(self, session, keep_alive) && epoch_of(ep) == epoch) {
            try {
                send_fin(self, ep, session, connection_id, stream_id); // counted before it is sent: a finish under that send sends none
            } catch (...) {
                const auto give = [&ep, server_role, epoch](std::uint64_t cid, std::uint64_t sid, std::uint64_t bytes) {
                    if (epoch_of(ep) == epoch)
                        give_back(ep, cid, sid, bytes, server_role);
                };
                refused_send_ends(self, ep, session, connection_id, stream_id, give, epoch); // its refusal settled here
                throw;
            }
        }
        call.finish();
        return frame.fin_sent;
    }

    /// The forms by identifiers: one search, one owner. For a session of qb's base alone: one of a type of one's own may be
    /// registered under other ids than those it says, and `stream_goes_on()` compares what `held()` finds before and after.
    template <typename Endpoint>
    [[nodiscard]] static bool
    flush_found(io_handler &self, Endpoint &ep, std::shared_ptr<StreamSession> const &found, bool server_role) {
        if constexpr (tracks_stream())
            return flush_kept(self, ep, *found, found, server_role);
        else
            return self.__flush_session__(ep, *found, server_role);
    }
    template <typename Endpoint>
    [[nodiscard]] static bool
    finish_found(io_handler &self, Endpoint &ep, std::shared_ptr<StreamSession> const &found, bool server_role) {
        if constexpr (tracks_stream())
            return finish_kept(self, ep, *found, found, server_role);
        else
            return self.__finish_session__(ep, *found, server_role);
    }

    /// `registerSession()`. `AtAStart`: for a stream the peer started, told by a drain (`unmarked`).
    template <bool AtAStart>
    [[nodiscard]] static StreamSession *
    register_(io_handler &self, std::uint64_t connection_id, std::uint64_t stream_id) {
        // The map keeps its own reference, so the pointer outlives this temporary owner. On a facade -- an endpoint --
        // it is one call of the endpoint (Huly QB-1283): a creation hook that sends never hears what
        // another handler under that send threw, which refused the session for it; that goes on once the registration
        // is done.
        // What a session taken out of this stream owed is given back once the new one is registered: a credit drains
        // the endpoint's events outside a dispatch, and a close it delivers before the new session exists left that
        // session registered for a closed stream.
        std::uint64_t owed = 0;
        if constexpr (detail::on_qbs_endpoint<Derived>) {
            auto                                                                          &ep    = endpoint_carrying(self);
            auto                                                                           call  = call_on(ep);
            const auto                                                                     epoch = epoch_of(ep);
            const unmarked<its_transport<std::remove_reference_t<decltype(ep)>>, AtAStart> marks{{ep, epoch}};
            const kept_session admitted{self, admit_session(self, connection_id, stream_id, owed, marks)}; // released framed
            if (owed > 0 && marks()) [[unlikely]] // its hook ended no transport: still this connection's
                give_back_through_facade(self, connection_id, stream_id, owed);
            call.finish();
            // A close that credit delivered may have forgotten it: what the registry still holds is returned, never a
            // session only this frame kept alive -- its last owner, released under a frame of the endpoint (Huly QB-1284).
            return admitted.still_registered();
        } else
            return admit_session(self, connection_id, stream_id, owed, unmarked<no_transport, false>{}).get();
    }

    /// `admit_in_call()` for data fed to qb's endpoint while no call of it is open: in one of its own. Out of line: the
    /// path of every read is the other one.
    template <typename Endpoint>
    [[nodiscard]] QB_NOINLINE QB_COLD static bool
    admit_outside_a_call(io_handler &self, Endpoint &ep, event::stream_data const &ev, bool server_role) {
        auto       call = call_on(ep);
        const bool told = admit_in_call(self, ep, ev, server_role);
        call.finish();
        return told;
    }

    template <typename Endpoint>
    [[nodiscard]] QB_GNU_ALWAYS_INLINE static bool
    admit_in_call(io_handler &self, Endpoint &ep, event::stream_data const &ev, bool server_role) {
        // Its acts are this connection's: none after an end of its transport under this call -- a connect() from the
        // close's handler made connection 0 another one.
        const auto epoch = epoch_of(ep);
        const auto give  = [&ep, server_role, epoch](std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t bytes) {
            if (epoch_of(ep) == epoch)
                give_back(ep, connection_id, stream_id, bytes, server_role);
        };
        if (!self.qb_registry_._ended_streams.empty()) [[unlikely]] {
            if (const auto it = self.qb_registry_._ended_streams.find({ev.connection_id, ev.id});
                it != self.qb_registry_._ended_streams.end()) {
                drop_ended_stream_data(ep, it, ev, server_role);
                return false;
            }
        }
        if constexpr (tracks_stream()) {
            if (!self.qb_registry_._taken_out.empty() && !self._sessions.contains({ev.connection_id, ev.id})) [[unlikely]] {
                if (auto *const taken = taken_out_holding(self, {ev.connection_id, ev.id})) {
                    // Its session was taken out of the registry, its stream still that session's: no second session
                    // admitted mid-stream. What comes is dropped and given back, and the peer's half is
                    // stopped at its first such data that does not end it, as a finished stream's: it kept sending into
                    // a session nobody fed.
                    // Decided and recorded before any call: a credit or a stop made outside a dispatch drains the
                    // endpoint's events, whose close may erase the entry `taken` points into.
                    const bool stop = !ev.fin && !std::exchange(taken->read_stopped, true);
                    end_then_give(
                        [&] {
                            if (stop)
                                ep.stop_stream(ev.connection_id, ev.id, 0);
                        },
                        [&] { give(ev.connection_id, ev.id, ev.payload.size()); });
                    return false;
                }
            }
        }
        const auto stop = [&ep, epoch](std::uint64_t connection_id, std::uint64_t stream_id) {
            if (epoch_of(ep) == epoch)
                ep.stop_stream(connection_id, stream_id, 0);
        };
        const its_transport<Endpoint> same{ep, epoch};
        std::uint64_t                 later = 0; // what a session the read ended held: given back after the reset
        const fed                     how   = feed_session(self, ev, stop, give, later, same);
        // Its creation hook or its session's handlers ended the transport the read began on: nothing of this stream is
        // the connection's that is the endpoint's now -- no reset, no credit, no hand-over, and the endpoint is not
        // told the old connection's data.
        if (!same()) [[unlikely]]
            return false;
        const auto reset = [&] {
            ep.reset_stream(ev.connection_id, ev.id, 1);
        };
        switch (how) {
            case fed::taken:
                break;
            case fed::dropped: // a taken-out session's stream it left unended: remembered as ended, stopped when finished
                return false;
            case fed::refused: // after the reset: only the connection's window moves
                end_then_give(reset, [&] { give(ev.connection_id, ev.id, later + ev.payload.size()); });
                return false;
            case fed::ended:
                end_then_give(reset, [&] { give(ev.connection_id, ev.id, later); });
                return false;
            case fed::gone:
                return false; // a hand-over reset or finished it, or the stream is no longer its own
        }
        if (later == 0) [[likely]] {
            // The registry's session of the stream -- the one fed, or one a handler under the read registered in its
            // place --, held across its hand-over, whose sends run the program's code. With nothing to hand over nothing
            // runs (nothing_to_hand_over()): looked up, not held, and the transport is the one checked after the read.
            const auto at = self._sessions.find(stream_key{ev.connection_id, ev.id});
            if (at == self._sessions.end())
                return true;
            if (nothing_to_hand_over(*at->second)) [[likely]]
                return true;
            // Its owner is released under a frame of the endpoint, then the transport is read (hand_over_kept()). A
            // hand-over that ended the transport -- its send's drain failed, the close's handler connected again --, or
            // the session's destructor at that release: the old connection's data is not told.
            return still_goes_on(hand_over_kept(self, ep, at->second, server_role)) && same();
        }
        // It ended under the read: what the read consumed is given back after its hand-over's reset or FIN -- and given
        // back when that hand-over throws. The registry's session of the stream is held across that hand-over alone, its
        // owner released under a frame of the endpoint before the credit and before the transport is read.
        auto end = detail::stream_end::open;
        end_then_give(
            [&] {
                if (auto session = owner_of(self, ev.connection_id, ev.id))
                    end = hand_over_kept(self, ep, std::move(session), server_role);
            },
            [&] { give(ev.connection_id, ev.id, later); });
        return still_goes_on(end) && same();
    }

    /// What a stream's close may throw as it settles the stream -- a credit, a reset or a stop that the backend refuses --,
    /// kept while the close goes on: its mark leaves, and the facade's handler is told (Huly QB-1399). qb's endpoint holds
    /// it as it holds what a handler throws (`endpoint::hold()`): it goes on from the outermost call. An endpoint of one's
    /// own holds nothing: the first goes on once the registry's work is done (`go_on()`), a later one is logged.
    template <typename Endpoint>
    struct refused_at_a_close {
        struct nothing {};

        Endpoint                                                                          &endpoint;
        std::conditional_t<detail::on_qbs_endpoint<Endpoint>, nothing, std::exception_ptr> first = {};

        template <typename Step>
        void
        keep(Step &&step) {
            try {
                step();
            } catch (...) {
                if constexpr (detail::on_qbs_endpoint<Endpoint>)
                    static_cast<detail::endpoint_of<Endpoint> &>(endpoint).hold("a QUIC stream's settlement at its close");
                else if (!first)
                    first = std::current_exception();
                else
                    qb::io::async::detail::log_handler_exception("a QUIC stream's settlement at its close", "the first failure goes on");
            }
        }
        void
        go_on() {
            if constexpr (!detail::on_qbs_endpoint<Endpoint>)
                if (first) [[unlikely]]
                    std::rethrow_exception(std::move(first));
        }
    };

    template <typename Endpoint>
    static void
    forget_in_call(io_handler &self, Endpoint &ep, event::stream_closed const &ev, bool server_role) {
        const stream_key             key{ev.connection_id, ev.id};
        refused_at_a_close<Endpoint> refused{ep};
        const bool marked_before = self.__is_ended_stream__(ev.connection_id, ev.id); // a mark this close makes is not stopped
        // Its credit, made outside a dispatch, may deliver a close, and the release of its session is the program's code: another
        // transport started there takes no credit of this one's, and keeps its own mark of the stream.
        const its_transport<Endpoint> same{ep, epoch_of(ep)};
        // Nothing of the stream is ours any more once it closed whole. A close of one half -- the peer's reset of its
        // own, a stop of our read: the backend says so (`one_half`), its reason cannot (a whole close after
        // any reset or stop reports `reset` too) -- leaves our sending half to whoever still holds its session, which
        // may answer, finish or reset it: told gone at every close, a session held past the peer's reset could neither
        // finish nor reset our half, and the stream never closed. A stream with one half of ours closes
        // whole.
        const auto halves = halves_of(ev.id, server_role);
        const bool whole  = !ev.one_half || !halves.send || !halves.read;
        const auto at     = self._sessions.find(key);
        if (self.qb_registry_._feeding) [[unlikely]]
            closes_under_its_making(self, ev, whole);
        if (at != self._sessions.end()) {
            std::size_t unread = 0;
            if constexpr (takes_input()) {
                if (auto *const read = feeding(self, *at->second))
                    read->forgotten = true; // its read gives back the whole of what it was handed (feed_session())
                else if constexpr (tracks_stream()) {
                    if (!tracked(*at->second).qb_buffered_io_._input_returned)
                        unread = input_of(*at->second);
                } else if (!marked_before && !disposed(*at->second)) // one its read ended was given back then
                    unread = input_of(*at->second);
            }
            if (whole)
                set_stream_gone(*at->second); // whoever still holds it: nothing of its stream is ours any more
            else if constexpr (tracks_stream()) {
                // Past a close of one half our sending half is still its session's, told when the stream closes whole,
                // and settled if it leaves it unended -- at once when nobody else holds it: erased below, it dies here.
                // Its input is given back here, not again at its end.
                if (!self.qb_registry_._ending && !disposed(*at->second))
                    remember_taken_out(self, key, at->second, false);
            }
            let_go(self, at); // under a frame of its own: its destructor is the program's (Huly QB-1284)
            if (same()) [[likely]]
                refused.keep([&] { give_back(ep, ev.connection_id, ev.id, unread, server_role); });
        } else if (!self.qb_registry_._taken_out.empty()) [[unlikely]] {
            refused.keep([&] {
                if (whole)
                    taken_out_stream_closed(self, ep, key, server_role);
                else
                    taken_out_half_closed(self, ep, key, server_role); // a live one keeps our sending half
            });
        }
        if (!self.qb_registry_._ended_streams.empty() && same()) [[unlikely]] {
            if (const auto it = self.qb_registry_._ended_streams.find({ev.connection_id, ev.id});
                it != self.qb_registry_._ended_streams.end()) {
                if (it->second == ended_stream::finished && ev.reason == qb::io::quic::stream_close_reason::stop_sending && marked_before) {
                    it->second = ended_stream::stopped; // before the call: it may deliver the stop's own close
                    refused.keep([&] { ep.stop_stream(ev.connection_id, ev.id, 0); });
                } else
                    self.qb_registry_._ended_streams.erase(it);
            }
        }
        refused.go_on();
    }
    /// The transport an admission began on: whether it is still the endpoint's, and whether a refused stream of a
    /// connection is still to close there. Not when the connection's sessions were cleared under the making of the stream's
    /// session (`cleared`) by its close or its listener's, told there: nothing more of it comes, and a mark would stay. The
    /// endpoint, a server of qb's, tells that close from a clear of the program's: the peer is gone from it, or it is
    /// closed. An endpoint of one's own is asked for its epoch alone.
    template <typename Endpoint>
    struct its_transport {
        Endpoint     &endpoint;
        std::uint64_t epoch;

        /// Whether a close may be told under the making of the session (`making_frame`).
        static constexpr bool told_inside = true;

        [[nodiscard]] bool
        operator()() const noexcept {
            return epoch_of(endpoint) == epoch;
        }
        [[nodiscard]] bool
        holds(std::uint64_t connection_id, bool cleared) const noexcept {
            if constexpr (detail::on_qbs_endpoint<Endpoint>)
                if (cleared && qbs().server_role() && connection_id != 0 && closed(connection_id))
                    return false;
            return (*this)();
        }
        /// Whether the connection whose sessions were cleared is closed: no clear of the program's.
        [[nodiscard]] bool
        closed(std::uint64_t connection_id) const noexcept {
            if constexpr (detail::on_qbs_endpoint<Endpoint>)
                return serves_nothing() || (qbs().server_role() && connection_id != 0 && !qbs().is_connected_peer(connection_id));
            else
                return false;
        }
        /// Whether no stream of it is left to reset: it ended, or its endpoint is closed. Not a server's connection that
        /// `closed()` tells by the peers it was told connected: a backend may tell none.
        [[nodiscard]] bool
        over() const noexcept {
            if constexpr (detail::on_qbs_endpoint<Endpoint>)
                if (serves_nothing())
                    return true;
            return !(*this)();
        }

    private:
        [[nodiscard]] auto const &
        qbs() const noexcept {
            return static_cast<detail::endpoint_of<Endpoint> const &>(endpoint);
        }
        /// Whether its endpoint is closed and reaches no started backend. The state alone does not say it: one that closed,
        /// then was given a backend that the program started, opens streams there, its state still closed (Huly QB-1389).
        [[nodiscard]] bool
        serves_nothing() const noexcept {
            return qbs().current_state() == detail::endpoint_of<Endpoint>::state::closed && !qbs().serves_past_its_close();
        }
    };
    /// A registry fed with no endpoint: nothing ends under it, and a refused stream is remembered.
    struct no_transport {
        static constexpr bool told_inside = true;
        [[nodiscard]] constexpr bool
        operator()() const noexcept {
            return true;
        }
        [[nodiscard]] constexpr bool
        holds(std::uint64_t, bool) const noexcept {
            return true;
        }
        [[nodiscard]] constexpr bool
        closed(std::uint64_t) const noexcept {
            return false;
        }
        [[nodiscard]] constexpr bool
        over() const noexcept {
            return false;
        }
    };
    /// An admission whose refusal resets nothing (`registerSession()`): its stream is not remembered. `AtAStart`: at the
    /// start of a stream, in a drain. No close is told under it -- the drain tells them once the event under way was
    /// handled, and lets the session go then --, but its transport may end there: another start, a transport that failed.
    template <typename Transport, bool AtAStart>
    struct unmarked : Transport {
        static constexpr bool told_inside = !AtAStart;
        [[nodiscard]] constexpr bool
        holds(std::uint64_t, bool) const noexcept {
            return false;
        }
    };
    /// What feeding a stream's data did (`feed_session()`).
    enum class fed : std::uint8_t {
        taken,   ///< Its session took it: the hand-over of the stream's session follows -- of the one its handler registered
                 ///< for the stream, when it did. What the read consumed of a session that ended is in
                 ///< `later`: given back after that hand-over's reset or FIN.
        dropped, ///< The stream is remembered as ended, or is a taken-out session's: dropped, and what it carried given
                 ///< back here; one the read remembered as finished stopped
                 ///< first.
        refused, ///< No session took it -- the admission was refused, the read bound ended the session, its taken-out
                 ///< session died unended --: what it carried is to be given back, and the stream reset.
        ended,   ///< Its session took it and ended, disposed of here: its stream is to be reset.
        gone,    ///< Its session took it and was disposed of: by a hand-over its handler ran -- that hand-over reset or
                 ///< finished its stream, and what the read was handed is given back -- or here, ended when its stream
                 ///< was no longer its own (closed whole, its connection's sessions cleared, another session registered
                 ///< for it), or no session was made, the stream closed meanwhile: nothing is reset. Also when a creation hook
                 ///< ended the transport the read began on: nothing is marked, the stream being another connection's.
    };

    /// `stop` stops the peer's half of a stream the read remembers as finished (`nullptr`: no endpoint to stop it).
    /// What a session the read ends still held is added to `later`: the facade gives it back after its reset of the
    /// stream (fed::refused, fed::ended); a finished stream's is given back here, after its stop.
    /// `same` says whether the transport the read began on is still the endpoint's (`its_transport`): a creation hook that
    /// ended it -- a connect() from the close's handler -- left nothing to mark here, the stream being another
    /// connection's.
    template <typename Stop, typename Credit, typename Same>
    [[nodiscard]] QB_GNU_ALWAYS_INLINE static fed
    feed_session(io_handler &self, event::stream_data const &ev, Stop const &stop, Credit &credit, std::uint64_t &later, Same const &same) {
        const auto gather = [&later](std::uint64_t, std::uint64_t, std::uint64_t bytes) noexcept {
            later += bytes;
        };
        if (self.__is_ended_stream__(ev.connection_id, ev.id)) [[unlikely]] {
            // Its session ended: dropped, never fed to a new one -- and given back, as __admit_stream_data__() gives it
            // back (Huly QB-1283: feed_stream_data() dropped it uncredited). The facades drop it before this.
            if (!ev.payload.empty())
                credit(ev.connection_id, ev.id, ev.payload.size());
            return fed::dropped;
        }
        if constexpr (tracks_stream()) {
            if (!self.qb_registry_._taken_out.empty() && !self._sessions.contains({ev.connection_id, ev.id})) [[unlikely]] {
                if (const auto at = self.qb_registry_._taken_out.find({ev.connection_id, ev.id}); at != self.qb_registry_._taken_out.end()) {
                    if (left_unended(at->second)) {
                        // Its session left it unended -- dropped by its holder, disposed of outside its end:
                        // remembered as ended, what its input held given back. A stream whose FIN left
                        // is finished: what came dropped and given back; another the facade resets, then gives back
                        // what came. A second session admitted here read the middle of the stream.
                        const auto how = abandon_taken_out(self, at, [](stream_key const &) noexcept {}, gather);
                        if (how == ended_stream::reset)
                            return fed::refused;
                        return dropped_at_finished(self, ev, stop, credit, later);
                    }
                    if (taken_out_holding(self, at->first)) {
                        // Its stream is still that session's: nothing admits a second session mid-stream.
                        // What comes is dropped, and given back.
                        if (!ev.payload.empty())
                            credit(ev.connection_id, ev.id, ev.payload.size());
                        return fed::dropped;
                    }
                }
            }
        }
        // One admission, and the owner it returns keeps the session alive across the protocol's handlers. What a
        // session taken out of this stream owed is given back once the new one is admitted.
        std::uint64_t      owed     = 0;
        auto const        &admitted = admit_session(self, ev.connection_id, ev.id, owed, same);
        const kept_session keep_alive{self, admitted}; // released under a frame
        if (owed > 0) [[unlikely]]
            credit(ev.connection_id, ev.id, owed);
        if (!keep_alive.shared()) {
            // Refused here -- the cap, a session that could not be made, a creation hook that removed it or threw --: the
            // facade resets the stream, so its admission remembered it as ended, and what the batch still holds for it is
            // dropped, not refused (reset) again. Not at stream_started, where nothing resets it: its first data admits it
            // again, as after a hook that removed it.
            if (!same()) [[unlikely]]
                return fed::gone; // its hook ended the transport the read began on
            if (closed_as_made_(admitted)) [[unlikely]] {
                if (!ev.payload.empty())
                    credit(ev.connection_id, ev.id, ev.payload.size());
                return fed::gone;
            }
            return fed::refused;
        }
        auto *session = keep_alive.shared().get();
        if (disposed(*session)) [[unlikely]] {
            // Disposed of outside its end -- its end marks its stream first, and this one is not marked: a `dispose()`
            // the registry was not told of (a session with no server hands nothing back) --: its stream was left
            // unended, settled here -- forgotten, remembered as ended, what its input held given back; the
            // facade resets it, unless its FIN left (finished: what came is dropped and given back).
            std::size_t unread = input_of(*session);
            if constexpr (tracks_stream()) {
                if (tracked(*session).qb_buffered_io_._input_returned || feeding(self, *session))
                    unread = 0; // a read still on the stack gives back its own input
            }
            const bool finished = fin_left(*session);
            if (const auto at = self._sessions.find({ev.connection_id, ev.id}); at != self._sessions.end() && at->second == keep_alive.shared())
                erase_indexed_(self, at);
            if (!same()) [[unlikely]]
                return fed::gone; // its hook ended the transport the read began on
            mark_ended(self, {ev.connection_id, ev.id}, finished ? ended_stream::finished : ended_stream::reset);
            later += unread;
            if (!finished)
                return fed::refused;
            return dropped_at_finished(self, ev, stop, credit, later);
        }
        if constexpr (!detail::has_qbs_state<StreamSession>)
            return feed_one_of_ones_own(self, ev, keep_alive.shared(), credit, later);
        else if constexpr (takes_input()) {
            const auto before = detail::session_part(*session).pendingRead();
            if (!detail::session_part(*session).append(ev.payload)) {
                // Its read-buffer guard ended it (buffer_overflow): disposed of -- told on(event::disconnected) --
                // before the facade resets its stream (its stream was reset, and the session told nothing).
                end_session(self, *session, ended_stream::reset, gather);
                return fed::refused;
            }
            const auto available = before + ev.payload.size();
            feed_frame read{session, false, self.qb_registry_._feeding};
            bool       ok;
            {
                const feeding_scope reading{self, read}; // popped on every way out of the read
                ok = under_a_frame(self,
                                   [session] { return detail::session_part(*session).process(); }); // the program's handlers (Huly QB-1284)
            }
            const bool    forgotten = read.forgotten;
            std::uint64_t consumed  = 0; // given back once the read's end is known: after the reset that ends it
            if (disposed(*session)) [[unlikely]] {
                // A handler disposed of the session directly or ran a hand-over that ended it in the middle
                // of the read. The frames are released one by one, after each
                // handler: what the read consumed before that one, what it consumed after, what the input still holds
                // -- none of it will be given back by anyone else (end_session() leaves a session being fed to its
                // read). Given back at once, as a whole; nothing more to do (the frames before were lost, and
                // a read that ended with nothing to write reset the stream again).
                if constexpr (tracks_stream())
                    tracked(*session).qb_buffered_io_._input_returned = true;
                if (available > 0)
                    credit(ev.connection_id, ev.id, available);
                return fed::gone;
            }
            if (forgotten) [[unlikely]] {
                // Its stream closed in the middle of the read -- a handler's send delivered the close (a facade of
                // one's own that feeds outside a drain) -- and __forget_stream__() left what its input holds to this read:
                // nothing of it will be read, and given back at the close it would have been counted twice -- once
                // there, once as the frames the read went on to consume. Given back whole, here, once.
                if (available > 0)
                    credit(ev.connection_id, ev.id, available);
            } else if (const auto after = detail::session_part(*session).pendingRead(); available >= after) {
                consumed = available - after;
                if constexpr (tracks_stream()) {
                    if (!self.qb_registry_._taken_out.empty()) [[unlikely]]
                        taken_out_read(self, {ev.connection_id, ev.id}, *session, after); // its own handlers took it out
                }
            }
            const bool goes_on = keeps_its_stream(self, {ev.connection_id, ev.id}, *session);
            if (!goes_on && (!ok || reason_of(*session) != 0)) [[unlikely]] {
                // It ended, and its stream is no longer its own -- it closed whole under the read, a handler cleared
                // its connection's sessions or registered another session for it, or (a type of one's own) the registry
                // let go of it --: disposed of here, whatever it queued, its stream not reset -- no hand-over is its
                // own any more (Huly QB-1283: resetting it here reset it again, its close told twice;
                // one with output queued was left, never told its end).
                if (consumed > 0)
                    credit(ev.connection_id, ev.id, consumed);
                end_session(self, *session, ended_stream::reset, credit);
                return fed::gone;
            }
            if (!ok && goes_on && detail::session_part(*session).pendingWrite() == 0 && !ended_by_its_protocol(*session)) {
                later += consumed; // the facade resets the stream, then gives back what came with what it held
                end_session<!tracks_stream()>(self, *session, ended_stream::reset, gather);
                return fed::ended;
            }
            if (goes_on && (!ok || reason_of(*session) != 0))
                later += consumed; // it ended: its hand-over resets or finishes the stream, then what came is given back
            else if (consumed > 0)
                credit(ev.connection_id, ev.id, consumed);
            // ok, or it ended with output queued -- its hand-over resets it --, or its protocol ended it -- its
            // hand-over delivers and finishes its stream --; one whose stream another session took goes
            // on with its holder, and the hand-over that follows is the new session's.
        }
        return fed::taken;
    }

    /// The read of a session of a type of one's own, on no io base of qb's, as 3.3.0 made it: its `append()`, its
    /// `process()`, and its `dispose()` when the read says it ends with nothing left to write. Nothing else is asked of
    /// it: what else it has under a name of qb's bases is the program's (`detail::has_qbs_state`). Its stream is the
    /// registry's to settle, under the key the data came with, whatever ids its type says: remembered as ended when its
    /// read refuses the data or ends, what its input holds given back after the reset, and not at the close, whatever it
    /// keeps. One let go of under its own read left its stream to another session, or to none: nothing is reset for it.
    template <typename Credit>
    [[nodiscard]] static fed
    feed_one_of_ones_own(io_handler &self, event::stream_data const &ev, std::shared_ptr<StreamSession> const &held, Credit &credit,
                         std::uint64_t &later) {
        if constexpr (takes_input()) {
            auto             &session = *held;
            const stream_key  key{ev.connection_id, ev.id};
            const std::size_t before = input_of(session);
            if (!session.append(ev.payload)) {
                if (keeps_its_stream(self, key, session)) {
                    later += before; // and the data itself, whether the refusal stored it or not (fed::refused)
                    mark_ended(self, key, ended_stream::reset);
                }
                return fed::refused;
            }
            const std::size_t available = before + ev.payload.size();
            feed_frame        read{held.get(), false, self.qb_registry_._feeding};
            bool              ok;
            {
                const feeding_scope reading{self, read};
                ok = under_a_frame(self, [&session] { return static_cast<bool>(session.process()); });
            }
            // What the read consumed -- the whole of it when its stream closed under the read (`__forget_stream__()`).
            const std::size_t after    = read.forgotten ? 0 : input_of(session);
            const std::size_t consumed = available >= after ? available - after : 0;
            if (!ok && session.pendingWrite() == 0) {
                const bool ends_its_stream = keeps_its_stream(self, key, session);
                if (ends_its_stream) {
                    later += consumed + after; // the facade resets the stream, then gives it back
                    mark_ended(self, key, ended_stream::reset);
                } else if (consumed > 0)
                    credit(ev.connection_id, ev.id, consumed);
                under_a_frame(self, [&session] { session.dispose(); });
                return ends_its_stream ? fed::ended : fed::gone;
            }
            if (consumed > 0)
                credit(ev.connection_id, ev.id, consumed);
        }
        return fed::taken;
    }

    /// Whether a hand-over of the session would send nothing, tell nothing and end nothing -- what
    /// `drain_stream_output()` then answers `detail::stream_end::open` for: asked after each data event, in line. The session is
    /// connected and not disposed of, its output is empty, its protocol has not ended it, and it has no
    /// `on(event::eos)`, which every hand-over tells. A session on no io base of qb's has no such state: its output
    /// alone answers. One whose `pendingWrite()` may throw is handed over in full, which settles what it throws.
    [[nodiscard]] static bool
    nothing_to_hand_over(StreamSession &session) noexcept {
        if constexpr (qb::has_on<StreamSession, qb::io::async::event::eos>)
            return false;
        else if constexpr (!gives_output())
            return !detail::has_qbs_state<StreamSession>;
        else if constexpr (!requires(StreamSession &s) {
                               { detail::session_part(s).pendingWrite() } noexcept;
                           })
            return false;
        else if constexpr (detail::has_qbs_state<StreamSession>)
            return detail::session_part(session).pendingWrite() == 0 && detail::state_of(session).is_connected() && !disposed(session)
                   && !ended_by_its_protocol(session);
        else
            return detail::session_part(session).pendingWrite() == 0;
    }

    /// Whether a session's class takes the data of its stream: what 3.3.0's registry asked it for, by these names, of a
    /// type of one's own too. One that does not is fed nothing, and asked nothing of an input.
    [[nodiscard]] static constexpr bool
    takes_input() noexcept {
        return requires(StreamSession &s, std::string_view data) {
            detail::session_part(s).append(data);
            detail::session_part(s).process();
        };
    }
    /// What the session's input holds, unread.
    [[nodiscard]] static std::size_t
    input_of(StreamSession &session) {
        if constexpr (takes_input())
            return detail::session_part(session).pendingRead();
        else
            return 0;
    }
    /// Whether a session's class has an output to hand over, the same: its ids are asked for the sends of that output,
    /// and of no other class -- an `id()` elsewhere may be anything, a player's name.
    [[nodiscard]] static constexpr bool
    gives_output() noexcept {
        return requires(StreamSession &s) {
            detail::session_part(s).pendingWrite();
            detail::session_part(s).out();
            detail::session_part(s).id();
        };
    }

    /// Whether that output is one of qb's pipes (`detail::is_qbs_pipe`).
    [[nodiscard]] static constexpr bool
    gives_a_pipe() noexcept {
        if constexpr (gives_output())
            return detail::is_qbs_pipe<std::remove_cvref_t<decltype(detail::session_part(std::declval<StreamSession &>()).out())>>;
        else
            return false;
    }

    /// The ids a session says its stream has, each converted as a send's arguments are. A type of one's own with no
    /// output says none: nothing of it is handed over, reset or finished, as `drain_stream_output()` answers for it.
    [[nodiscard]] static stream_key
    ids_said_by(StreamSession &session) {
        if constexpr (gives_output()) {
            const std::uint64_t connection_id = detail::session_part(session).connection_id();
            const std::uint64_t stream_id     = detail::session_part(session).id();
            return {connection_id, stream_id};
        } else
            return {};
    }

    /// Whether a class's `send_stream_data()` is that of qb's endpoint, not one of its own that hides it: a hand-over asks
    /// first whether the endpoint has a started backend to give the output to.
    template <typename Endpoint>
    static constexpr bool sends_through_qbs = requires {
        requires detail::on_qbs_endpoint<Endpoint>;
        typename std::integral_constant<void (detail::endpoint_of<Endpoint>::*)(std::uint64_t, std::uint64_t, std::span<const std::byte>, bool),
                                        &Endpoint::send_stream_data>;
    };
    template <typename Endpoint>
    [[nodiscard]] static detail::endpoint_of<Endpoint> &
    qbs_endpoint(Endpoint &ep) noexcept {
        return static_cast<detail::endpoint_of<Endpoint> &>(ep);
    }
    /// The send of a hand-over: the endpoint's `send_stream_data()`, nothing once the transport it began on ended. The
    /// hand-over asks for a started backend before it (`nobody_takes_it()`, Huly QB-1389), and the backend that said so is in
    /// place as long as that transport lasts: one replaced, or started again, moves the epoch.
    template <typename Endpoint>
    struct endpoints_send {
        Endpoint     &ep;
        std::uint64_t epoch;

        [[nodiscard]] bool
        has_a_started_backend() const noexcept {
            return qbs_endpoint(ep).serves_a_started_backend();
        }
        void
        operator()(std::uint64_t connection_id, std::uint64_t stream_id, std::span<const std::byte> data, bool fin) const {
            if (epoch_of(ep) != epoch)
                return;
            if constexpr (sends_through_qbs<Endpoint>)
                qbs_endpoint(ep).send_to_the_backend(connection_id, stream_id, data, fin);
            else
                ep.send_stream_data(connection_id, stream_id, data, fin);
        }
    };
    /// Whether a `Send` needs a started backend: one that goes through qb's endpoint. A send of the program's is made as in
    /// 3.3.0, whatever its endpoint's backend.
    template <typename Send>
    struct asks_its_backend : std::false_type {};
    template <typename Endpoint>
    struct asks_its_backend<endpoints_send<Endpoint>> : std::bool_constant<sends_through_qbs<Endpoint>> {};
    /// Whether the endpoint has no started backend to give a session's output to: it stays the session's (Huly QB-1389). Read
    /// before the output is, in place of the test that `send_stream_data()` makes.
    template <typename Send>
    [[nodiscard]] QB_GNU_ALWAYS_INLINE static bool
    nobody_takes_it(Send const &send) noexcept {
        if constexpr (asks_its_backend<Send>::value)
            return !send.has_a_started_backend();
        else
            return false;
    }
    /// The same of the FIN owed by a session its protocol ended, its output delivered: kept too, the session not ended -- it
    /// ended, its stream marked finished, and no FIN ever left. None is owed on a stream that is gone, whose FIN went out, or
    /// with no half of ours.
    template <typename Endpoint>
    [[nodiscard]] QB_NOINLINE static bool
    nobody_takes_its_fin(io_handler const &self, StreamSession &session, Endpoint &ep) {
        if constexpr (gives_output())
            return !qbs_endpoint(ep).serves_a_started_backend() && !stream_gone(session) && !fin_already_sent(self, session)
                   && halves_of(ids_said_by(session).stream_id, qbs_endpoint(ep).server_role()).send;
        else
            return false;
    }
    /// Whether a `Send` is a call of qb's endpoint itself, which reads its stack's mark as the program's code under it
    /// returns: no frame of the registry around it (`send_under_a_frame()`). Not a send of one's own, nor one made on a
    /// class derived from that endpoint, whose `send_stream_data()` may be the program's.
    template <typename Send>
    struct sends_itself : std::false_type {};
    template <typename Endpoint>
    struct sends_itself<endpoints_send<Endpoint>>
        : std::bool_constant<detail::on_qbs_endpoint<Endpoint> && std::is_same_v<Endpoint, detail::endpoint_of<Endpoint>>> {};

    /// The hand-over of a facade: the session's output given to the endpoint (`drain_stream_output()`, which drops what
    /// a session whose stream is gone, or whose FIN went out, still has), then its stream reset with the refusal code 1
    /// when it had ended, or finished (FIN) when its protocol ended it and the stream has a half of ours -- neither for
    /// a stream that is gone: it closed before the hand-over or under its sends, or its connection's sessions were
    /// cleared. Its ids are read first: a server-associated session's `dispose()` hands it back
    /// to its server. Every caller holds the session across it (a lookup of its own was a second one of the
    /// registry per data event).
    template <typename Endpoint>
    static detail::stream_end
    hand_over_what_it_holds(io_handler &self, Endpoint &ep, StreamSession &session, bool server_role) {
        const auto [connection_id, stream_id] = ids_said_by(session);
        // Its acts are the connection's it began on: none once a handler under its sends ended the transport -- a
        // session of one's own carries no "stream gone" to stop them.
        const auto epoch = epoch_of(ep);
        const auto give  = [&ep, server_role, epoch](std::uint64_t cid, std::uint64_t sid, std::uint64_t bytes) {
            if (epoch_of(ep) == epoch)
                give_back(ep, cid, sid, bytes, server_role);
        };
        try {
            const auto end = self.drain_stream_output(session, endpoints_send<Endpoint>{ep, epoch}, give);
            if (stream_gone(session) || epoch_of(ep) != epoch) [[unlikely]]
                return end; // nothing of its stream is ours: no reset of a closed stream (its close told twice), no FIN
            if (end == detail::stream_end::ended)
                ep.reset_stream(connection_id, stream_id, 1);
            else if (end == detail::stream_end::delivered && halves_of(stream_id, server_role).send && !fin_already_sent(self, session))
                send_fin(self, ep, session, connection_id, stream_id); // its output delivered: FIN
            else if (end == detail::stream_end::gone) [[unlikely]] {
                // A direct dispose(), including one in on(eos), can leave the session registered, its stream unended:
                // a session with no server hands nothing back at its dispose(), and a type of one's own may still say
                // it is connected once disposed of. Nothing of its output left (drain_stream_output()); its stream is
                // ended here as every stream a disposal left unended -- at a data event (feed_session()), after a drain
                // for one taken out (abandon_taken_out()) --: the session forgotten, the stream remembered as ended and
                // reset with code 1, finished instead when its FIN left. A session its end disposed of had its stream
                // marked first: nothing more. A read on the stack gives back its own input; the rest is given back
                // after the reset, claimed first so that a credit that reenters gives none twice. The answer is `ended`
                // when it reset the stream -- nothing more to reset here --, `gone` when its FIN left: a finished
                // stream, which the peer's next data stops (dropped_at_finished()).
                return end_what_a_disposal_left(self, ep, session, connection_id, stream_id, give);
            }
            return end;
        } catch (...) {
            refused_send_ends(self, ep, session, connection_id, stream_id, give, epoch);
            throw;
        }
    }

    /// What a send the backend refused leaves, settled where it was refused: no later hand-over of the session is
    /// scheduled, and the peer waited for the rest. A session the refusal ended (end_on_refused_send())
    /// is disposed of; one its protocol ended and disposed of already, whose FIN did not leave, is remembered as reset,
    /// not finished; and the stream is reset. The reset is contained: what threw first goes on. `epoch`: the endpoint's
    /// when the operation that sent began -- its dispose tells `on(disconnected)`, whose handler may end the transport
    /// and connect again: nothing is then marked, reset or given back on the new connection.
    template <typename Endpoint, typename Credit>
    static void
    refused_send_ends(io_handler &self, Endpoint &ep, StreamSession &session, std::uint64_t connection_id, std::uint64_t stream_id,
                      Credit &credit, std::uint64_t epoch) noexcept {
        if (stream_gone(session) || epoch_of(ep) != epoch)
            return;
        try {
            std::uint64_t owed = 0;
            if (!disposed(session)) {
                if (reason_of(session) == 0)
                    return; // not ended: nothing was refused here
                end_session(self, session, ended_stream::reset,
                            [&owed](std::uint64_t, std::uint64_t, std::uint64_t bytes) noexcept { owed += bytes; });
            } else if (fin_left_unsent(session))
                mark_ended(self, {connection_id, stream_id}, ended_stream::reset);
            else
                return;
            if (epoch_of(ep) != epoch) [[unlikely]]
                return; // its dispose's handler ended the transport: the stream was the old connection's
            end_then_give([&] { ep.reset_stream(connection_id, stream_id, 1); }, // first: then only the connection's window moves
                          [&] {
                              if (owed > 0 && epoch_of(ep) == epoch)
                                  credit(connection_id, stream_id, owed);
                          });
        } catch (...) {
            // the first exception goes on; this later one is said, as the endpoint logs a later one
            qb::io::async::detail::log_handler_exception("a QUIC stream's settlement after its refused send", "the first failure goes on");
        }
    }

    /// A session of qb's own base whose FIN left (its send returned); a type of one's own carries no such state.
    [[nodiscard]] static bool
    fin_left(StreamSession &session) noexcept {
        if constexpr (tracks_stream())
            return tracked(session)._fin_went;
        else
            return false;
    }

    /// A session of qb's own base whose FIN was counted and did not leave: its send was refused.
    [[nodiscard]] static bool
    fin_left_unsent(StreamSession &session) noexcept {
        if constexpr (tracks_stream())
            return tracked(session)._fin_sent && !tracked(session)._fin_went;
        else
            return false;
    }

    /// The FIN of the session's stream, counted before it is sent -- a finish of the same session that a handler under
    /// the send makes sends none --, and recorded as having left once its send returned. A send throws
    /// only when the backend refused the FIN (the endpoint holds what fails after the backend took it): it stays
    /// counted and the session ends, settled where it was refused -- disposed of, its stream reset.
    template <typename Endpoint>
    static void
    send_fin(io_handler &self, Endpoint &ep, StreamSession &session, std::uint64_t connection_id, std::uint64_t stream_id) {
        if constexpr (sends_through_qbs<Endpoint>) {
            if (!qbs_endpoint(ep)._backend_started) [[unlikely]]
                return fin_on_one_handed_over(self, ep, session, connection_id, stream_id);
        }
        fin_sent_for(self, session);
        try {
            if constexpr (sends_through_qbs<Endpoint>)
                qbs_endpoint(ep).send_to_the_backend(connection_id, stream_id, std::span<const std::byte>{}, true);
            else
                ep.send_stream_data(connection_id, stream_id, std::span<const std::byte>{}, true);
        } catch (...) {
            end_on_refused_send(session);
            throw;
        }
        fin_went_for(self, session); // its send returned: the FIN left (the endpoint holds what fails after the backend took it)
    }
    /// `send_fin()` on a backend no start of the endpoint's own returned on: sent once the backend is known to be started,
    /// else not -- the stream is not finished (Huly QB-1389).
    template <typename Endpoint>
    QB_NOINLINE QB_COLD static void
    fin_on_one_handed_over(io_handler &self, Endpoint &ep, StreamSession &session, std::uint64_t connection_id, std::uint64_t stream_id) {
        if (qbs_endpoint(ep).serves_a_started_backend())
            send_fin(self, ep, session, connection_id, stream_id);
    }

    /// A send the backend refused (it threw): the session ends (`buffer_overflow`) unless something ended it first;
    /// where it was refused it is disposed of and its stream reset (`refused_send_ends()`).
    static void
    end_on_refused_send(StreamSession &session) noexcept {
        if constexpr (detail::has_qbs_state<StreamSession>) {
            if (reason_of(session) == 0)
                detail::state_of(session).disconnect(static_cast<int>(qb::io::async::event::disconnect_reason::buffer_overflow));
        }
    }

    /// The session's stream's FIN goes out: counted on the session -- nothing it writes after leaves (a session of qb's
    /// own base, `detail::session_base`) -- and told to the finishes of it on the stack (`__finish_session__()`).
    static void
    fin_sent_for(io_handler &self, StreamSession &session) noexcept {
        if constexpr (tracks_stream())
            tracked(session)._fin_sent = true;
        for (auto *frame = self.qb_registry_._finishing; frame; frame = frame->prev) {
            if (frame->session == std::addressof(session))
                frame->fin_sent = true;
        }
    }

    /// The reads on the stack (`_feeding`): this one pushed for the session's `process()`, popped on every way out of
    /// it -- a `process()` of a type of one's own that throws included (Huly QB-1283: its frame was left on the stack,
    /// dead, and read by the next close).
    struct feeding_scope {
        io_handler &owner;
        feed_frame &frame;

        feeding_scope(io_handler &o, feed_frame &f) noexcept
            : owner(o)
            , frame(f) {
            // The address of a frame on the stack, stored in the registry: g++ 12 and later (-Wdangling-pointer, in -Wall)
            // cannot see that it is taken back on every way out of the scope that holds the frame. A false positive,
            // silenced at this one store, in every unit that compiles the header: a consumer's -Werror included.
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#endif
            owner.qb_registry_._feeding = &frame;
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic pop
#endif
        }
        feeding_scope(feeding_scope const &)            = delete;
        feeding_scope &operator=(feeding_scope const &) = delete;
        ~feeding_scope() noexcept {
            owner.qb_registry_._feeding = frame.prev;
        }
    };

    /// The finishes on the stack (`_finishing`): this one pushed for its call, popped on every way out of it.
    struct finishing_scope {
        io_handler   &owner;
        finish_frame &frame;

        finishing_scope(io_handler &o, finish_frame &f) noexcept
            : owner(o)
            , frame(f) {
            // -Wdangling-pointer cannot see that the frame is taken back on every way out (see feeding_scope).
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#endif
            owner.qb_registry_._finishing = &frame;
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic pop
#endif
        }
        finishing_scope(finishing_scope const &)            = delete;
        finishing_scope &operator=(finishing_scope const &) = delete;
        ~finishing_scope() noexcept {
            owner.qb_registry_._finishing = frame.prev;
        }
    };

    /// Whether the session's stream's FIN went out already (a finish, its protocol's hand-over). A session of qb's own
    /// base carries it; for a type of one's own, the finishes of it on the stack do: one under the FIN's send of
    /// another sent a second FIN.
    [[nodiscard]] static bool
    fin_already_sent(io_handler const &self, StreamSession &session) noexcept {
        if constexpr (tracks_stream())
            return tracked(session)._fin_sent;
        else {
            for (auto const *frame = self.qb_registry_._finishing; frame; frame = frame->prev) {
                if (frame->session == std::addressof(session) && frame->fin_sent)
                    return true;
            }
            return false;
        }
    }

    /// A session the registry lets go while its stream's sending half is still ours (`_taken_out`): kept to be told
    /// when nothing of its stream is ours any more, and settled when it leaves that stream unended. `input_owed`: what
    /// its input holds was not given back -- taken out by the application --, and is at its end or at its stream's
    /// close. Its destruction is counted (`session_base::_taken_out_notice`). One that cannot be kept (an allocation
    /// failed) is told nothing, as before, and that is logged.
    static void
    remember_taken_out(io_handler &self, stream_key const &key, std::shared_ptr<StreamSession> const &session, bool input_owed,
                       std::size_t unread = 0) noexcept {
        try {
            make_the_counts(self);
            index_if_new_(
                self, key,
                self.qb_registry_._taken_out.insert_or_assign(key, taken_out{session, input_owed, unread, tracked(*session)._fin_went}).second);
            tracked(*session)._taken_out_notice = self.qb_registry_._taken_out_deaths;
        } catch (...) {
            log_untracked_take_out();
        }
    }

    /// What a session's input holds unread, recorded on its taken-out entry: none while its read is on the stack --
    /// that read records it when it returns (`taken_out_read()`).
    [[nodiscard]] static std::size_t
    unread_of(io_handler &self, StreamSession &session) noexcept {
        return feeding(self, session) ? 0 : input_of(session);
    }

    /// The read of a session its own handlers took out of the registry returned: what its input still holds is recorded
    /// on its entry.
    static void
    taken_out_read(io_handler &self, stream_key const &key, StreamSession const &session, std::size_t unread) noexcept {
        if (const auto at = self.qb_registry_._taken_out.find(key);
            at != self.qb_registry_._taken_out.end() && at->second.session.lock().get() == std::addressof(session))
            at->second.unread = unread;
    }

    /// The session's FIN left -- its send returned --: recorded on the session, and on its taken-out entry when it has
    /// one. A stream it leaves unended after that is finished, never reset.
    static void
    fin_went_for(io_handler &self, StreamSession &session) noexcept {
        if constexpr (tracks_stream()) {
            tracked(session)._fin_went = true;
            if (!self.qb_registry_._taken_out.empty()) [[unlikely]] {
                const auto at =
                    self.qb_registry_._taken_out.find({detail::session_part(session).connection_id(), detail::session_part(session).id()});
                if (at != self.qb_registry_._taken_out.end() && at->second.session.lock().get() == std::addressof(session))
                    at->second.fin_went = true;
            }
        }
    }

    /// A session whose entry leaves the list while it lives: its destruction is no longer counted, and it still knows
    /// whether the registry is there (`outlived()`).
    static void
    untrack_notice(io_handler &self, StreamSession &session) noexcept {
        if constexpr (tracks_stream())
            tracked(session)._taken_out_notice = uncounted(self);
    }

    /// Whether a taken-out session left its stream unended: it was destroyed, or disposed of outside its end -- told by
    /// its `dispose()` (`disposed_unended()`), or found disposed: a session with no server hands nothing back.
    [[nodiscard]] static bool
    left_unended(taken_out const &entry) noexcept {
        if (entry.disposed)
            return true;
        const auto held = entry.session.lock();
        return !held || disposed(*held);
    }

    /// A session of qb's own base disposed of outside its end -- a direct `dispose()` --, its stream still ours: its
    /// entry, kept or made (one the registry held owed its input), is settled after the endpoint's next drain. What its
    /// input holds is recorded now; a read on the stack gives its own back.
    static void
    disposed_unended(io_handler &self, stream_key const &key, StreamSession &session) noexcept {
        const std::size_t unread = tracked(session).qb_buffered_io_._input_returned ? 0 : unread_of(self, session);
        if (const auto at = self.qb_registry_._taken_out.find(key);
            at != self.qb_registry_._taken_out.end() && at->second.session.lock().get() == std::addressof(session)) {
            at->second.unread   = unread;
            at->second.disposed = true;
        } else if (const auto reg = self._sessions.find(key);
                   !self.qb_registry_._ending && reg != self._sessions.end() && reg->second.get() == std::addressof(session)) {
            remember_taken_out(self, key, reg->second, true, unread);
            const auto made = self.qb_registry_._taken_out.find(key);
            if (made == self.qb_registry_._taken_out.end())
                return; // not kept (logged): told nothing, as before
            made->second.disposed = true;
        } else
            return;
        if (self.qb_registry_._taken_out_deaths)
            ++*self.qb_registry_._taken_out_deaths;
    }

    /// A taken-out session that left its stream unended -- dropped by its holder, or disposed of outside its end --
    /// while the stream goes on: remembered as ended, what its input held when last seen given back. Its stream is
    /// `finished` when its FIN left -- the peer's next data stops it, as a finished session's --, else `reset`, and
    /// `reset(key)` resets it, as the end of a session that leaves its stream unfinished does; what is given back comes
    /// after the reset. Returns how.
    template <typename Reset, typename Credit>
    static ended_stream
    abandon_taken_out(io_handler &self, typename taken_out_map_t::iterator at, Reset &&reset, Credit &credit) {
        const stream_key   key    = at->first;
        const std::size_t  unread = at->second.input_owed ? at->second.unread : 0;
        const ended_stream how    = at->second.fin_went ? ended_stream::finished : ended_stream::reset;
        if (const auto held = at->second.session.lock())
            untrack_notice(self, *held);
        self.qb_registry_._taken_out.erase(at);
        mark_ended(self, key, how);
        end_then_give(
            [&] {
                if (how == ended_stream::reset)
                    reset(key);
            },
            [&] {
                if (unread > 0)
                    credit(key.connection_id, key.stream_id, unread);
            });
        return how;
    }

    /// The taken-out sessions that left their streams unended since the last call -- counted at their destruction or at
    /// a disposal outside their end -- settled (`abandon_taken_out()`), not only at their own stream's next event,
    /// which may never come. Run after each drain of the facade's endpoint's events
    /// (`event::drained`): a read, the timer, a call that sends, credits, resets or stops -- never under a call
    /// that holds a session it has not kept alive. One call of the endpoint: what a handler under its resets throws goes
    /// on from it. It allocates the list of the entries to settle and each stream's mark as ended (a list it cannot make
    /// counts one more death); one whose reset or credit fails is logged, and the others are settled.
    template <typename Endpoint>
    static void
    settle_taken_out(io_handler &self, Endpoint &ep, bool server_role) {
        if (self.qb_registry_._taken_out_deaths && self.qb_registry_._taken_out_deaths->load(std::memory_order_relaxed) != 0) [[unlikely]]
            settle_what_died(self, ep, server_role);
    }
    template <typename Endpoint>
    QB_NOINLINE QB_COLD static void
    settle_what_died(io_handler &self, Endpoint &ep, bool server_role) {
        self.qb_registry_._taken_out_deaths->exchange(0); // a death counted from here on is settled by this call or the next
        // One call of the endpoint: what a handler under its resets throws goes on from its end -- never caught below,
        // and logged as what it is not. Its credits are the connection's it began on.
        auto       call  = call_on(ep);
        const auto epoch = epoch_of(ep);
        const auto give  = [&ep, server_role, epoch](std::uint64_t cid, std::uint64_t sid, std::uint64_t bytes) {
            if (epoch_of(ep) == epoch)
                give_back(ep, cid, sid, bytes, server_role);
        };
        const auto reset = [&ep, epoch](stream_key const &k) {
            if (epoch_of(ep) == epoch)
                ep.reset_stream(k.connection_id, k.stream_id, 1);
        };
        // The entries to settle are listed in one walk of the table, then each looked up again before it is settled: a
        // reset made outside a dispatch drains the endpoint's events, which may change the list (abandon_taken_out()
        // erases its entry before it calls out). One left unended meanwhile is the next settlement's: its death is
        // counted after the exchange above. A list that could not be made counts one more death, so that the next drain
        // settles what this one could not list (Huly QB-1284).
        for (auto const &key : taken_out_left_unended_(self)) {
            if (epoch_of(ep) != epoch) [[unlikely]]
                break; // a reset's drain ended the transport: what is left named the old connection, cleared with it
            const auto at = self.qb_registry_._taken_out.find(key);
            if (at == self.qb_registry_._taken_out.end() || !left_unended(at->second))
                continue;
            try {
                abandon_taken_out(self, at, reset, give);
            } catch (...) {
                log_unsettled_take_out(); // its reset or its credit failed -- the backend refused, an allocation --: the others are settled
            }
        }
        call.finish();
    }

    QB_NOINLINE QB_COLD static void
    log_unsettled_take_out() noexcept {
        QB_LOG_WARN("[qb-io] the stream a QUIC stream session taken out of the registry left unended could not be reset or "
                    "given back (the backend refused, or an allocation failed): it is remembered as ended, and its connection's "
                    "close releases it");
    }

    /// What `registerSession()` gives back through: the facade's endpoint, when it is one -- recognised as
    /// `registerSession()` recognises it (`detail::on_qbs_endpoint`). Owed input came on a stream we read: no reading
    /// half to ask for (`give_back()`). A handler with no endpoint has no window to give back to.
    static void
    give_back_through_facade(io_handler &self, std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t bytes) {
        if constexpr (detail::on_qbs_endpoint<Derived>) {
            if (bytes > 0)
                qb::detail::class_part<endpoint>(static_cast<Derived &>(self)).extend_stream_credit(connection_id, stream_id, bytes);
        }
    }

    QB_NOINLINE QB_COLD static void
    log_untracked_take_out() noexcept {
        QB_LOG_WARN("[qb-io] a QUIC stream session let out of the registry could not be kept to be told its stream's close (an "
                    "allocation failed): it is told nothing of it");
    }

    /// The entry of a session that leaves (`disconnected(StreamSession &)`, a refusal), when it is that session's. One
    /// whose session died, or was disposed of outside its end, is left to the settlement.
    static void
    forget_taken_out(io_handler &self, stream_key const &key, StreamSession const *session) noexcept {
        if (self.qb_registry_._taken_out.empty()) [[likely]]
            return;
        const auto at = self.qb_registry_._taken_out.find(key);
        if (at == self.qb_registry_._taken_out.end() || !session || at->second.disposed)
            return;
        if (const auto held = at->second.session.lock(); held.get() == session) {
            untrack_notice(self, *held);
            self.qb_registry_._taken_out.erase(at);
        }
    }

    /// The end of a session taken out (`end_session()`): its entry forgotten. Whether its input was owed: given back at
    /// its end. Another session's entry, or one to settle, is left.
    [[nodiscard]] static bool
    take_out_ends(io_handler &self, stream_key const &key, StreamSession &session) noexcept {
        if (self.qb_registry_._taken_out.empty()) [[likely]]
            return false;
        const auto at = self.qb_registry_._taken_out.find(key);
        if (at == self.qb_registry_._taken_out.end() || at->second.disposed)
            return false;
        const auto held = at->second.session.lock();
        if (held.get() != std::addressof(session))
            return false; // another session's, or one that died: the settlement's
        const bool owed = at->second.input_owed;
        untrack_notice(self, session);
        self.qb_registry_._taken_out.erase(at);
        return owed;
    }

    /// The entry of the taken-out session whose stream this still is; none when it left it unended -- its entry is the
    /// settlement's (feed_session(), a close, settle_taken_out()) --, is gone or was disposed of.
    [[nodiscard]] static taken_out *
    taken_out_holding(io_handler &self, stream_key const &key) noexcept {
        const auto at = self.qb_registry_._taken_out.find(key);
        if (at == self.qb_registry_._taken_out.end() || at->second.disposed)
            return nullptr;
        const auto held = at->second.session.lock();
        return held && !stream_gone(*held) && !disposed(*held) ? &at->second : nullptr;
    }

    /// The registry admits another session for the stream of one taken out: that one is told its stream is gone -- two
    /// sessions wrote one stream, and its end reset the new one's --, and what it owed is given back through `credit`
    /// (Huly QB-1283: its entry, kept for its end, was overwritten when the new one was taken out in turn).
    template <typename Credit>
    static void
    taken_out_replaced(io_handler &self, stream_key const &key, Credit &credit) {
        if (const auto at = self.qb_registry_._taken_out.find(key); at != self.qb_registry_._taken_out.end())
            taken_out_settled(self, at, credit);
    }

    /// The stream of a taken-out session closed whole: it is told so, what it owed given back, its entry forgotten.
    template <typename Endpoint>
    static void
    taken_out_stream_closed(io_handler &self, Endpoint &ep, stream_key const &key, bool server_role) {
        const auto at = self.qb_registry_._taken_out.find(key);
        if (at == self.qb_registry_._taken_out.end())
            return;
        const auto give = [&ep, server_role](std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t bytes) {
            give_back(ep, connection_id, stream_id, bytes, server_role);
        };
        taken_out_settled(self, at, give);
    }

    /// One half of a taken-out session's stream closed. A live session keeps our sending half; one that
    /// left it unended is settled (`abandon_taken_out()`: reset unless its FIN left).
    template <typename Endpoint>
    static void
    taken_out_half_closed(io_handler &self, Endpoint &ep, stream_key const &key, bool server_role) {
        const auto at = self.qb_registry_._taken_out.find(key);
        if (at == self.qb_registry_._taken_out.end() || !left_unended(at->second))
            return;
        const auto epoch = epoch_of(ep);
        const auto give  = [&ep, server_role, epoch](std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t bytes) {
            if (epoch_of(ep) == epoch) // its reset failed no transport
                give_back(ep, connection_id, stream_id, bytes, server_role);
        };
        abandon_taken_out(self, at, [&ep](stream_key const &k) { ep.reset_stream(k.connection_id, k.stream_id, 1); }, give);
    }

    /// Nothing of a taken-out session's stream is its own any more -- the stream closed whole, or the registry admitted
    /// another session for it: it is told so, what it owed given back -- what its input holds, or what it held when
    /// last seen when it left the stream unended --, its entry forgotten. Its end gives back
    /// nothing more.
    template <typename Credit>
    static void
    taken_out_settled(io_handler &self, typename taken_out_map_t::iterator at, Credit &credit) {
        const stream_key key    = at->first;
        const bool       owed   = at->second.input_owed;
        const bool       left   = left_unended(at->second);
        std::size_t      unread = left && owed ? at->second.unread : 0;
        const auto       taken  = std::move(at->second.session); // an owner for its marks alone, none across the credit
        self.qb_registry_._taken_out.erase(at);
        if (const auto held = taken.lock()) {
            untrack_notice(self, *held);
            set_stream_gone(*held);
            if constexpr (takes_input()) {
                if (owed && !left && !disposed(*held)) {
                    if (auto *const read = feeding(self, *held))
                        read->forgotten = true; // its read gives back the whole of what it was handed (feed_session())
                    else
                        unread = input_of(*held);
                }
            }
        }
        if (unread > 0)
            credit(key.connection_id, key.stream_id, unread);
    }
    /// The chunk a refused send left goes back to the pipe it was taken from, before what was written there since: the
    /// session of a type of one's own finds all of it at its next hand-over, as when the send read it in place.
    template <typename Pipe>
    static void
    takes_back(Pipe &out, Pipe &chunk) {
        if (!out.empty()) [[unlikely]]
            chunk.put(out.begin(), out.size());
        out = std::move(chunk);
    }

    /// The hand-over of an output of a type of the program's own, as 3.3.0 made it: each send reads the output in place, and
    /// what it was given is freed after it. No object of that type is made, moved or copied -- it may be of a type that
    /// cannot be --, and it is asked what 3.3.0 asked alone: `begin()`, `size()`, `free_front()`, `empty()`, `reset()` and
    /// `reorder()`. A hand-over of the same session that a handler under such a send makes finds what that send was given
    /// still at the output's front (`_in_eos`, a `send_frame`): it gives what follows, and leaves the freeing to the
    /// first -- given again, it went out twice, and freed twice it passed the output's end. A send that throws
    /// leaves the output whole. Called with an output to give.
    template <typename Send>
    static void
    hand_over_in_place(io_handler &self, StreamSession &session, Send &send) {
        send_frame *const under = sent_from(self, session);
        do {
            if (ended_under_its_send(session) || disposed(session)) // under the send before this one: nothing more leaves
                return;
            auto             &out  = detail::session_part(session).out();
            const std::size_t from = under ? under->given : 0;
            const std::size_t held = out.size();
            if (under && held <= from)
                return;
            const std::size_t size = held - from;
            const auto        give = [&] {
                if (stream_gone(session) || fin_already_sent(self, session)) // dropped, as from a pipe
                    return;
                send_under_a_frame(self, send, session,
                                   std::span<const std::byte>(reinterpret_cast<const std::byte *>(out.begin()) + from, size));
                if constexpr (requires(StreamSession &s) { detail::session_part(s).account_written(size); })
                    detail::session_part(session).account_written(size);
            };
            const auto refused = [&]() noexcept { // the backend's own refusal: it took nothing
                if constexpr (detail::has_qbs_state<StreamSession>)
                    end_on_refused_send(session);
            };
            if (under) {
                under->given += size; // before the send: a hand-over under it gives what follows
                try {
                    give();
                } catch (...) {
                    if (under->given == from + size)
                        under->given = from;
                    refused();
                    throw;
                }
                continue;
            }
            std::size_t given = 0;
            {
                sending_scope sending{self, session, size};
                try {
                    give();
                } catch (...) {
                    refused();
                    throw;
                }
                given = sending.frame.given;
            }
            out.free_front(given);
            if (out.empty())
                out.reset();
            else
                out.reorder();
        } while (detail::session_part(session).pendingWrite() > 0);
    }
    /// The send of this session's output, read in place, that is on the stack; none when there is none.
    [[nodiscard]] static send_frame *
    sent_from(io_handler const &self, StreamSession const &session) noexcept {
        for (auto *frame = self.qb_registry_._in_eos; frame; frame = frame->prev) {
            if (!frame->session && static_cast<send_frame *>(frame)->sending == std::addressof(session))
                return static_cast<send_frame *>(frame);
        }
        return nullptr;
    }
    /// A send of an output read in place, on the stack: pushed for the send, popped on every way out of it.
    struct sending_scope {
        io_handler &owner;
        send_frame  frame;

        sending_scope(io_handler &o, StreamSession const &session, std::size_t size) noexcept
            : owner(o)
            , frame{{nullptr, owner.qb_registry_._in_eos}, std::addressof(session), size} {
            // -Wdangling-pointer cannot see that the frame is taken back on every way out (see feeding_scope).
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#endif
            owner.qb_registry_._in_eos = &frame;
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic pop
#endif
        }
        sending_scope(sending_scope const &)            = delete;
        sending_scope &operator=(sending_scope const &) = delete;
        ~sending_scope() noexcept {
            owner.qb_registry_._in_eos = frame.prev;
        }
    };

    /// Whether the stream a session was read from is still its own: not once it is gone. A session type of one's own,
    /// which carries no such state, goes by the registry: not when another session is there under the stream's key, or
    /// none -- whatever ids its type says.
    [[nodiscard]] static bool
    keeps_its_stream(io_handler &self, stream_key const &key, StreamSession &session) noexcept {
        if constexpr (tracks_stream())
            return !stream_gone(session);
        else {
            const auto at = self._sessions.find(key);
            return at != self._sessions.end() && at->second.get() == std::addressof(session);
        }
    }
    /// Whether the session's stream goes on after its hand-over: not once it is gone. A session type of one's own,
    /// which carries no such state, goes by the registry: not when the registry held it before the hand-over and no
    /// longer does -- which also reads as gone a session a handler under its send unregistered.
    [[nodiscard]] static bool
    stream_goes_on(io_handler &self, StreamSession &session, std::shared_ptr<StreamSession> const &held_before) noexcept {
        if constexpr (tracks_stream())
            return !stream_gone(session);
        else
            return !held_before || held(self, session) != nullptr;
    }

    /// Whether a hand-over left the session to go on, its output given or still its own.
    [[nodiscard]] static constexpr bool
    still_goes_on(detail::stream_end end) noexcept {
        return end == detail::stream_end::open || end == detail::stream_end::held;
    }

    /// A stream ended -- reset or stopped --, then what it owed given back: after the end, so that only the
    /// connection's window moves, and given back all the same when the end throws -- the
    /// bytes were received, and a window never given them back shrank for good. The end's exception
    /// goes on; one the credit throws after it is logged, and dropped for it.
    template <typename End, typename Give>
    static void
    end_then_give(End &&end, Give &&give) {
        try {
            end();
        } catch (...) {
            try {
                give();
            } catch (...) {
                qb::io::async::detail::log_handler_exception("a QUIC stream's credit after its end failed", "the end's failure goes on");
            }
            throw;
        }
        give();
    }

    /// Bytes of the stream that no session will read, given back to the peer's credit (`extend_stream_credit()`, which
    /// moves the connection's window whatever the stream's state). Only a stream we read brings any: one with no
    /// reading half of ours is never credited (ngtcp2 refuses it, and the native backend would close the connection).
    template <typename Endpoint>
    static void
    give_back(Endpoint &ep, std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t bytes, bool server_role) {
        if (bytes > 0 && halves_of(stream_id, server_role).read)
            ep.extend_stream_credit(connection_id, stream_id, bytes);
    }

    /// Data on a stream the read just remembered as finished -- a session that left it unended after its FIN --:
    /// dropped, the peer's half stopped at it when it does not end that half, then what it carried and what the session
    /// held (`later`) given back, as drop_ended_stream_data() does with the data after it.
    /// No stop without an endpoint.
    template <typename Stop, typename Credit>
    [[nodiscard]] static fed
    dropped_at_finished(io_handler &self, event::stream_data const &ev, Stop const &stop, Credit &credit, std::uint64_t &later) {
        if constexpr (!std::is_null_pointer_v<Stop>) {
            if (!ev.fin) {
                const auto it = self.qb_registry_._ended_streams.find({ev.connection_id, ev.id});
                if (it != self.qb_registry_._ended_streams.end() && it->second == ended_stream::finished) {
                    it->second       = ended_stream::stopped; // before the call: it may deliver the stop's own close
                    const auto bytes = std::exchange(later, 0) + ev.payload.size();
                    end_then_give([&] { stop(ev.connection_id, ev.id); },
                                  [&] {
                                      if (bytes > 0)
                                          credit(ev.connection_id, ev.id, bytes);
                                  });
                    return fed::dropped;
                }
            }
        }
        if (const auto bytes = std::exchange(later, 0) + ev.payload.size(); bytes > 0)
            credit(ev.connection_id, ev.id, bytes);
        return fed::dropped;
    }

    /// Data for a stream whose session ended (`__admit_stream_data__()`): dropped, given back, and a `finished` stream
    /// stopped at its first data that does not end the peer's half.
    template <typename Endpoint>
    static void
    drop_ended_stream_data(Endpoint &ep, typename ended_map_t::iterator it, event::stream_data const &ev, bool server_role) {
        const auto epoch = epoch_of(ep);
        const bool stop  = it->second == ended_stream::finished && !ev.fin;
        if (stop)
            it->second = ended_stream::stopped; // before the call: it may deliver the stop's own close
        end_then_give(
            [&] {
                if (stop)
                    ep.stop_stream(ev.connection_id, ev.id, 0);
            },
            [&] {
                if (epoch_of(ep) == epoch) // the stop failed no transport: this connection is still the one
                    give_back(ep, ev.connection_id, ev.id, ev.payload.size(), server_role);
            });
    }

    /// The endpoint's transport epoch (`endpoint::transport_epoch()` of qb's endpoint among the class's bases), 0 for an
    /// endpoint of one's own, asked nothing: an operation gives back nothing once it moved under it --
    /// after a failure of the transport, connection 0 may be the next connection, which a connect() from the close's handler opened.
    template <typename Endpoint>
    [[nodiscard]] static std::uint64_t
    epoch_of(Endpoint const &ep) noexcept {
        if constexpr (detail::on_qbs_endpoint<Endpoint>)
            return static_cast<detail::endpoint_of<Endpoint> const &>(ep).transport_epoch();
        else
            return 0;
    }

    /// The read feeding this session (`feed_session()`), innermost first; none when no read is feeding it.
    [[nodiscard]] static feed_frame *
    feeding(io_handler &self, StreamSession const &session) noexcept {
        for (auto *read = self.qb_registry_._feeding; read; read = read->prev) {
            if (read->session == std::addressof(session))
                return read;
        }
        return nullptr;
    }
    /// The session the registry holds for this session's key, when it is this session: the owner a flush or a finish
    /// keeps across the hand-over (a close its send delivered may forget the session). None for one it does not hold.
    [[nodiscard]] static std::shared_ptr<StreamSession>
    held(io_handler &self, StreamSession &session) noexcept {
        if constexpr (gives_output()) {
            if (const auto it = self._sessions.find(ids_said_by(session));
                it != self._sessions.end() && it->second.get() == std::addressof(session))
                return it->second;
        }
        return nullptr;
    }

    /// The reason the session's io base ended it with -- never what a `disconnection_reason()` the session declares
    /// says. 0 for a session on no io base of qb's.
    [[nodiscard]] static int
    reason_of(StreamSession &session) noexcept {
        if constexpr (detail::has_qbs_state<StreamSession>)
            return detail::state_of(session).disconnection_reason();
        else
            return 0;
    }

    /// Whether its io base was disposed of. No for a session on no io base of qb's, whatever its class says of itself.
    [[nodiscard]] static bool
    disposed(StreamSession &session) noexcept {
        if constexpr (detail::has_qbs_state<StreamSession>)
            return detail::state_of(session).is_disposed();
        else
            return false;
    }

    /// A session that ended: its stream is remembered as ended (`how`) -- when its stream is still ours --, then it is
    /// disposed of -- told `on(event::disconnected)` --, and what its input still held is given back (`credit`) when
    /// the registry still holds it: it was received, and no one will read it -- unless a read is feeding it, which then
    /// gives back the whole of what it was handed and held. A session the registry no longer holds gives back nothing
    /// here: its stream's close gave its input back (`__forget_stream__()`), a cleared connection has no window left, and
    /// one the application took out of the registry took its input with it. The ids and the input's size are read
    /// first: a server-associated session's `dispose()` hands it back to its server, which may free it. A session
    /// disposed of already is left alone (told once, given back once). A session type with no output, whose ids are
    /// nobody's to ask, is disposed of alone. A session on no io base of qb's never ends here: `feed_one_of_ones_own()`.
    ///
    /// `FailedRead`: its read said it ends, with nothing left to write -- the one end 3.3.0 disposed of a session at, by the
    /// name `dispose()` of a class on `buffered_io` alone, which that class may have written. Its io base's anywhere else.
    template <bool FailedRead = false, typename Credit>
    static void
    end_session(io_handler &self, StreamSession &session, ended_stream how, Credit &&credit) {
        if constexpr (detail::has_qbs_state<StreamSession>) {
            if (disposed(session)) [[unlikely]]
                return;
            const auto dispose = [&session] { // its on(event::disconnected) (Huly QB-1284)
                if constexpr (FailedRead)
                    detail::session_part(session).dispose();
                else
                    detail::state_of(session).dispose();
            };
            if constexpr (gives_output()) {
                const stream_key  key    = ids_said_by(session);
                const std::size_t unread = input_of(session);
                // Only a stream still ours is remembered: one the application holds past its stream's close
                // -- forgotten there, its input given back (__forget_stream__()) -- or past its connection's sessions being
                // cleared left a mark no close would ever erase. One the application took out of the registry while its
                // stream goes on IS remembered: its hand-over resets that stream, and what the batch still holds for it
                // admitted a new session mid-stream. A session of qb's own base knows which
                // (`stream_gone()`); one of a type of one's own goes by the registry. What its input holds is given back
                // when the registry holds it, or it was taken out with its input (`_taken_out`; taken out, it
                // gave none back). Read before the dispose, which hands a server-associated session back to its server.
                const bool registered = held(self, session) != nullptr;
                const bool owed       = take_out_ends(self, key, session) || registered;
                const bool fed        = feeding(self, session) != nullptr; // a read feeding it gives its input back whole
                if (tracks_stream() ? !stream_gone(session) : registered)
                    mark_ended(self, key, how);
                if constexpr (tracks_stream())
                    tracked(session).qb_buffered_io_._input_returned = owed; // before dispose() can deliver a close
                under_a_frame(self, dispose);
                if (owed && unread > 0 && !fed)
                    under_a_frame(self, [&] { credit(key.connection_id, key.stream_id, unread); }); // a facade of one's own's
            } else
                under_a_frame(self, dispose);
        }
    }

    /// Whether the session's own real protocol ended it -- close_after_deliver(), a framing error: not ok(), and no
    /// other reason than protocol_error set. The NoProtocol sentinel of a raw session is never ok(): it does not count.
    /// ok() is read first: a protocol that goes on -- every read's -- answers there.
    QB_GNU_ALWAYS_INLINE static bool
    ended_by_its_protocol(StreamSession &session) noexcept {
        if constexpr (detail::has_qbs_state<StreamSession>) {
            if (detail::state_of(session).protocol()->ok()) [[likely]]
                return false;
            const int reason = reason_of(session);
            return (reason == 0 || reason == static_cast<int>(qb::io::async::event::disconnect_reason::protocol_error))
                   && detail::state_of(session).protocol() != qb::io::async::no_protocol();
        } else
            return false;
    }

    [[nodiscard]] static bool
    in_its_eos(io_handler const &self, StreamSession const &session) noexcept {
        for (auto const *frame = self.qb_registry_._in_eos; frame; frame = frame->prev) {
            if (frame->session == std::addressof(session))
                return true;
        }
        return false;
    }

    /// Tells the session `on(event::eos)`, what it throws contained (Huly QB-1283): unwound, it skipped the end of the
    /// hand-over and what the backend's batch still held. The session ends, as from its other handlers, with
    /// `handler_error` -- the reason qb-io set before it called the handler (protocol_error: its protocol ended it) is
    /// not the handler's own -- and its hand-over resets its stream: a throw in on(eos) aborts, as in
    /// io<>. The session is marked as in its on(eos) until the handler returns, on every way out (`_in_eos`), as the
    /// listener marks a dispatch (its `DispatchNode`).
    static void
    tell_eos(io_handler &self, StreamSession &session) {
        eos_frame frame{std::addressof(session), self.qb_registry_._in_eos};
        // -Wdangling-pointer cannot see that the frame is taken back on every way out (see feeding_scope).
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#endif
        self.qb_registry_._in_eos = &frame;
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic pop
#endif
        if constexpr (detail::has_qbs_state<StreamSession>) {
            const int before = reason_of(session);
            try {
                auto evt = qb::io::async::event::eos{};
                under_a_frame(self, [&] { session.on(std::move(evt)); }); // the program's handler (Huly QB-1284)
            } catch (...) {
                qb::io::async::detail::end_on_handler_exception(detail::state_of(session), "a QUIC stream session's on(event::eos)", before);
            }
        } else {
            try {
                auto evt = qb::io::async::event::eos{};
                under_a_frame(self, [&] { session.on(std::move(evt)); });
            } catch (...) {
                self.qb_registry_._in_eos = frame.prev;
                throw;
            }
        }
        self.qb_registry_._in_eos = frame.prev;
    }

    /// No room to remember a stream as ended (an allocation): logged. The registry is node-based and
    /// gives no reserve guarantee, so the insertion can fail at any size.
    QB_NOINLINE QB_COLD static void
    log_unremembered_end() noexcept {
        QB_LOG_WARN("[qb-io] a QUIC stream whose session ended could not be remembered as ended (an allocation failed): "
                    "what the backend still delivers for it finds what the registry holds -- the session that ended, "
                    "refused and reset again; or, a server-associated session forgotten at its disposal, a new session "
                    "admitted mid-stream");
    }

    static void
    mark_ended(io_handler &self, stream_key const &key, ended_stream how) noexcept {
        try {
            index_if_new_(self, key, self.qb_registry_._ended_streams.insert_or_assign(key, how).second);
        } catch (...) {
            log_unremembered_end();
        }
    }

    /// Whether the session is of qb's own stream-session base (`detail::session_base`), which carries what only the
    /// registry knows of its stream. A session type of one's own goes by the registry alone, as before.
    [[nodiscard]] static constexpr bool
    tracks_stream() noexcept {
        return qb::detail::derives_from<detail::session_base<StreamSession>, StreamSession>;
    }
    [[nodiscard]] static detail::session_base<StreamSession> &
    tracked(StreamSession &session) noexcept {
        return static_cast<detail::session_base<StreamSession> &>(session);
    }
    /// Whether nothing of the session's stream is ours any more: it closed whole, its connection's sessions were
    /// cleared, or -- taken out of the registry -- the registry admitted another session for it.
    [[nodiscard]] static bool
    stream_gone(StreamSession &session) noexcept {
        if constexpr (tracks_stream())
            return tracked(session)._stream_gone;
        else
            return false;
    }
    static void
    set_stream_gone(StreamSession &session) noexcept {
        if constexpr (tracks_stream())
            tracked(session)._stream_gone = true;
    }

    /// The creation hook threw (Huly QB-1283): what the registry holds under the key -- the new session, or one the
    /// hook installed in its place before it threw -- ends (`end_what_an_exception_left()`) and the
    /// registry forgets it: the stream is refused, as one the hook removed itself. A key the hook emptied stays empty, and
    /// one a session of another transport has by now is not `ours` (Huly QB-1382).
    /// Called from the `catch (...)` that contains the exception.
    QB_NOINLINE QB_COLD static void
    refuse_on_hook_exception(io_handler &self, stream_key const &key, bool ours) noexcept {
        qb::io::async::detail::log_handler_exception("a QUIC endpoint's on(StreamSession&)",
                                                     "the stream session ends (handler_error), its stream is refused");
        if (ours)
            end_what_an_exception_left(self, key);
    }

    /// The session of the stream could not be made: its constructor threw, or no memory was left for it or for its place
    /// in the registry (Huly QB-1382). Its stream is refused as by a creation hook that throws, and the constructor's own
    /// acts end as that hook's do: a session it had registered for the stream ends, a close it was told (`making`)
    /// leaves no mark. One it registered on another transport, which it started, is that transport's. The session made and
    /// not registered was let go before. Called from the `catch (...)` that contains the exception.
    template <typename Marks, typename Making>
    [[nodiscard]] QB_NOINLINE QB_COLD static auto
    refuse_unmade_(io_handler &self, stream_key const &key, Marks marks, Making const &making) noexcept
        -> std::shared_ptr<StreamSession> const & {
        qb::io::async::detail::log_handler_exception("the making of a QUIC stream session", "its stream is refused");
        if (marks())
            end_what_an_exception_left(self, key);
        return refuse_made_(self, key, marks, making.forgotten(), making.cleared());
    }

    /// The session registered under the key, if any, of a stream refused for an exception: ended (`handler_error`, told
    /// `on(event::disconnected)`), and forgotten.
    static void
    end_what_an_exception_left(io_handler &self, stream_key const &key) noexcept {
        auto it = self._sessions.find(key);
        if (it == self._sessions.end())
            return;
        const kept_session held{self, it->second}; // alive through its dispose, which may erase the key; released framed
        // A session the hook ended itself before it threw keeps that end and its reason -- read on its io
        // base, as it is ended there. One on no io base of qb's is let go, told nothing.
        if constexpr (detail::has_qbs_state<StreamSession>) {
            if (reason_of(*held.shared()) == 0)
                detail::state_of(*held.shared()).disconnect(static_cast<int>(qb::io::async::event::disconnect_reason::handler_error));
        }
        // Refused: its stream is not its own -- told so before its disposal, which a server-associated session hands back
        // to its server: read as a session disposed of outside its end, it was kept to be settled, and the stream reset a
        // second time, or at its first data after a refusal at stream_started.
        set_stream_gone(*held.shared());
        if constexpr (detail::has_qbs_state<StreamSession>)
            under_a_frame(self, [&held] { detail::state_of(*held.shared()).dispose(); }); // its on(event::disconnected) (Huly QB-1284)
        if (it = self._sessions.find(key); it != self._sessions.end() && it->second == held.shared())
            erase_indexed_(self, it);
    }

    /// The session the registry holds for the key: the admitted one, else a new one, else nullptr when
    /// the cap refuses a NEW key, or the creation hook removed the new session or threw (Huly QB-1283).
    /// `owed`: what a session taken out of this stream owed, collected for the caller to give back once the admission
    /// is done -- a credit made here drained the endpoint's events before the new session existed.
    ///
    /// The lookup of a stream already admitted -- every data event after a stream's first -- is in line; the admission
    /// of a new one is out of line (`admit_new_session()`). The answer is the table's own owner, or an empty one: a caller
    /// that keeps the session across the program's code takes an owner of its own. A refused stream is marked there when
    /// `marks` says so.
    template <typename Marks>
    [[nodiscard]] QB_GNU_ALWAYS_INLINE static auto
    admit_session(io_handler &self, std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t &owed, Marks marks)
        -> std::shared_ptr<StreamSession> const & {
        // The lookup comes first: the cap limits admission, never a stream it already admitted.
        if (auto it = self._sessions.find(stream_key{connection_id, stream_id}); it != self._sessions.end()) [[likely]]
            return it->second;
        return admit_new_session(self, connection_id, stream_id, owed, marks);
    }

    /// The making of a stream's session, on the stack until its answer: the stream's whole close and the clear of its
    /// connection's sessions, told under the session's constructor, under its creation hook, under the disposal of a
    /// session it left refused or under the release of its last owner, are told to this frame. A refusal then leaves no
    /// mark, and a session whose constructor was told a close is not registered.
    struct making_frame {
        opened_stream       opened; // what the frame points at: the key itself need not be in memory
        feed_frame          frame;
        const feeding_scope running;

        making_frame(io_handler &self, stream_key const &key) noexcept
            : opened{key}
            , frame{nullptr, false, self.qb_registry_._feeding, &opened}
            , running{self, frame} {}
        [[nodiscard]] bool
        forgotten() const noexcept {
            return frame.forgotten;
        }
        [[nodiscard]] bool
        cleared() const noexcept {
            return opened.cleared;
        }
    };
    /// The making of a session at the start of a stream (`unmarked`): no close is told under it.
    struct making_unframed {
        making_unframed(io_handler &, stream_key const &) noexcept {}
        [[nodiscard]] static constexpr bool
        forgotten() noexcept {
            return false;
        }
        [[nodiscard]] static constexpr bool
        cleared() noexcept {
            return false;
        }
    };

    /// A session made and not registered, let go under a frame of the endpoint. Out of line: its callers are inlined.
    QB_NOINLINE QB_COLD static void
    let_go_unplaced_(io_handler &self, std::shared_ptr<StreamSession> &session) noexcept {
        release_under_a_frame(self, std::move(session));
    }

    /// The session of a stream, given its ids: `StreamSession`'s constructor, then `assign_quic_ids()`, the program's own for a
    /// session of a type of its own.
    QB_GNU_ALWAYS_INLINE static std::shared_ptr<StreamSession>
    make_(io_handler &self, stream_key const &key) {
        const auto constructed = [&] {
            if constexpr (std::is_constructible_v<StreamSession, Derived &, std::uint64_t>)
                return std::make_shared<StreamSession>(static_cast<Derived &>(self), key.stream_id);
            else if constexpr (std::is_constructible_v<StreamSession, Derived &>)
                return std::make_shared<StreamSession>(static_cast<Derived &>(self));
            else if constexpr (std::is_constructible_v<StreamSession, std::uint64_t>)
                return std::make_shared<StreamSession>(key.stream_id);
            else
                return std::make_shared<StreamSession>();
        };
        std::shared_ptr<StreamSession> session = constructed();
        if constexpr (!std::is_constructible_v<StreamSession, Derived &, std::uint64_t>
                      && (std::is_constructible_v<StreamSession, Derived &> || !std::is_constructible_v<StreamSession, std::uint64_t>) )
            assign_stream_id(*session, key.stream_id); // a constructor that took no id: the two forms of the four that assigned it
        assign_quic_ids(*session, key.connection_id, key.stream_id);
        return session;
    }

    /// A session just made, given its place in the registry (`emplace_indexed_()`, which takes the owner last, once nothing may
    /// throw). When that throws -- no memory for the place -- the session is let go under a frame of the endpoint, its
    /// destructor being the program's, and the exception goes on.
    template <typename Owner>
    QB_GNU_ALWAYS_INLINE static std::pair<typename session_map_t::iterator, bool>
    place_made_(io_handler &self, stream_key const &key, Owner &&session) {
        try {
            return emplace_indexed_(self, key, std::forward<Owner>(session));
        } catch (...) {
            let_go_unplaced_(self, session);
            throw;
        }
    }

    /// `admit_session()` for a stream the registry holds no session of. A refused stream its caller resets is remembered as
    /// ended here, as it is refused, while a close that takes the mark away is still to come: `marks` says that its
    /// connection is still there, the frame of its making that its close was not told. Nothing of the program runs
    /// between that answer and the mark, and what runs after -- a credit's drain, a destructor, other admissions -- finds
    /// the mark made.
    template <typename Marks>
    [[nodiscard]] static std::shared_ptr<StreamSession> const &
    admit_new_session(io_handler &self, std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t &owed, Marks marks) {
        const stream_key key{connection_id, stream_id};
        if (self.qb_registry_._closing.slots) [[unlikely]] {
            if (self.qb_registry_._ending)
                return refuse_(self, key, marks); // the registry ends
            list_for_the_close_(self);            // this session is not of those the close under this call lets go
        }
        if (self.__is_ended_stream__(connection_id, stream_id)) [[unlikely]]
            return refuse_(self, key, marks); // its session ended: a server-associated one is forgotten at once
        if (self._max_stream_sessions > 0 && self._sessions.size() >= self._max_stream_sessions)
            return refuse_(self, key, marks);
        if constexpr (tracks_stream()) {
            const auto collect_owed = [&owed](std::uint64_t, std::uint64_t, std::uint64_t bytes) noexcept {
                owed += bytes;
            };
            if (!self.qb_registry_._taken_out.empty()) [[unlikely]]
                taken_out_replaced(self, key, collect_owed); // the stream is the new session's: the one taken out is told so
        }

        const auto held_now = [&self, &key]() noexcept -> std::shared_ptr<StreamSession> const & {
            const auto at = self._sessions.find(key);
            return at == self._sessions.end() ? nobody.refused.owner : at->second;
        };
        constexpr bool hooked = qb::has_on<Derived, StreamSession &>;

        [[maybe_unused]] const std::conditional_t<Marks::told_inside, making_frame, making_unframed> making{self, key};
        // A session that cannot be made -- its constructor throws, no memory for it or for its place in the registry --
        // refuses its stream, as a creation hook that throws does: what it throws is contained here (Huly QB-1382).
        try {
            // Its constructor is the program's (Huly QB-1284), and so may be what takes its ids: both run before the checks below,
            // and nothing of the program's between those and its registration (Huly QB-1382).
            std::shared_ptr<StreamSession> session = under_a_frame(self, [&] { return make_(self, key); });
            // Its transport ended under its making, its stream closed whole there, or its connection did: nothing would tell it
            // its end.
            if (!marks() || making.forgotten() || (making.cleared() && marks.closed(connection_id))) [[unlikely]] {
                let_go_unplaced_(self, session);
                return making.forgotten() || marks.over() ? nobody.closed.owner : nobody.refused.owner;
            }
            // Its making may have registered another session in the last place. One for the same stream has that place.
            const auto most = self._max_stream_sessions;
            if (most > 0 && self._sessions.size() >= most && !self._sessions.contains(key)) [[unlikely]] {
                let_go_unplaced_(self, session);
                return refuse_made_(self, key, marks, making.forgotten(), making.cleared());
            }

            if constexpr (!hooked) {
                if (const auto placed = place_made_(self, key, std::move(session)); placed.second) [[likely]]
                    return placed.first->second;
                release_under_a_frame(self, std::move(session)); // the one made here, never registered: its destructor runs framed
                return marks() ? held_now() : nobody.closed.owner;
            } else {
                if (!place_made_(self, key, session).second) [[unlikely]] {
                    release_under_a_frame(self, std::move(session));
                    return marks() ? held_now() : nobody.closed.owner;
                }
                // A frame of the hook's own, until the answer, when its making has none: one of the two is told.
                [[maybe_unused]] const std::conditional_t<Marks::told_inside, making_unframed, making_frame> hooking{self, key};
                const auto refuse_hooked = [&]() noexcept -> std::shared_ptr<StreamSession> const & {
                    return refuse_made_(self, key, marks, making.forgotten() || hooking.forgotten(), making.cleared() || hooking.cleared());
                };
                // What the hook throws is contained here (Huly QB-1283): unwound, it left the session registered and half
                // set up, and the backend's batch it was dispatched from lost every event after it. The session ends and
                // the stream is refused: no session.
                try {
                    under_a_frame(self, [&] { static_cast<Derived &>(self).on(*session); }); // the program's (Huly QB-1284)
                } catch (...) {
                    forget_taken_out(self, key, session.get()); // a hook that took it out: refused, no session taken out to keep
                    refuse_on_hook_exception(self, key, marks() || held_now() == session);
                    release_under_a_frame(self, std::move(session)); // the last owner, when the refusal let it go (Huly QB-1284)
                    return refuse_hooked();
                }
                // The hook may unregister this session, clear the registry or install another session
                // under the key: report what the registry holds now, not the local owner. One the hook took out is refused,
                // no session taken out to keep: this frame's owner was what made it look held. One it installed on another
                // transport, which it started, is no session of this stream (Huly QB-1382).
                if (auto const &held = held_now(); held == session) [[likely]]
                    return held;
                forget_taken_out(self, key, session.get());
                release_under_a_frame(self, std::move(session)); // the last owner, when the hook took it out (Huly QB-1284)
                auto const &kept = held_now();                   // another session the hook installed, if any
                return kept && marks() ? kept : refuse_hooked();
            }
        } catch (...) {
            return refuse_unmade_(self, key, marks, making);
        }
    }

    /// A refusal's answer, no session: its stream remembered as ended when a close of it is still to come (`marks`).
    template <typename Marks>
    [[nodiscard]] static std::shared_ptr<StreamSession> const &
    refuse_(io_handler &self, stream_key const &key, Marks marks, bool cleared = false) noexcept {
        if (!marks.holds(key.connection_id, cleared))
            return marks.over() ? nobody.closed.owner : nobody.refused.owner;
        mark_ended(self, key, ended_stream::reset);
        return nobody.refused.owner;
    }
    /// The same past the making of its session, which may have been told the close of the stream itself (`forgotten`).
    template <typename Marks>
    [[nodiscard]] static std::shared_ptr<StreamSession> const &
    refuse_made_(io_handler &self, stream_key const &key, Marks marks, bool forgotten, bool cleared) noexcept {
        return forgotten ? nobody.closed.owner : refuse_(self, key, marks, cleared);
    }
    /// Whether a refusal answered that its stream closed as its session was made, or its endpoint did, or its transport ended:
    /// nothing of it is left to reset, whoever admits it. `admitted` is the answer itself, never a copy of it.
    [[nodiscard]] static bool
    closed_as_made_(std::shared_ptr<StreamSession> const &admitted) noexcept {
        return std::addressof(admitted) == std::addressof(nobody.closed.owner);
    }

    static void
    assign_stream_id(StreamSession &session, std::uint64_t stream_id) {
        auto &stream = detail::session_part(session);
        if constexpr (requires { stream.assign_stream_id(stream_id); })
            stream.assign_stream_id(stream_id);
    }

    static void
    assign_quic_ids(StreamSession &session, std::uint64_t connection_id, std::uint64_t stream_id) {
        if constexpr (requires(StreamSession &s) { detail::session_part(s).assign_quic_ids(connection_id, stream_id); })
            detail::session_part(session).assign_quic_ids(connection_id, stream_id);
        else {
            assign_stream_id(session, stream_id);
            if constexpr (requires(StreamSession &s) { detail::session_part(s).assign_connection_id(connection_id); })
                detail::session_part(session).assign_connection_id(connection_id);
        }
    }

    /// A frame of the facade's endpoint, or nothing for a registry that no endpoint carries: qb's endpoint's own form
    /// -- the frames of its stack share one mark, nothing is linked (`endpoint::own_frame`) -- for a class derived from
    /// it, reached through that base (`detail::endpoint_of`), never by a name in the program's class. An automatic
    /// object of a function of the registry, none of which suspends.
    [[nodiscard]] static auto
    frame_of_the_endpoint(io_handler &self) noexcept {
        if constexpr (detail::on_qbs_endpoint<Derived>)
            return typename detail::endpoint_of<Derived>::own_frame{endpoint_carrying(self)}; // declared after the class
        else
            return 0;
    }

    /// One call of the facade's endpoint that the registry makes, `call_scope`'s rule: qb's endpoint's own form of it
    /// (`endpoint::own_call`, a frame of its stack, no node) for a class derived from it, reached through that base. An
    /// endpoint of one's own, on none of qb's, has no such call: a facade that opens one opens it around its own.
    template <typename Endpoint>
    [[nodiscard]] static auto
    call_on(Endpoint &ep) noexcept {
        if constexpr (detail::on_qbs_endpoint<Endpoint>)
            return typename detail::endpoint_of<Endpoint>::own_call{static_cast<detail::endpoint_of<Endpoint> &>(ep)};
        else {
            struct no_call {
                void
                finish() noexcept {}
            };
            return no_call{};
        }
    }

    /// Whether a call of qb's endpoint is open on the stack: one made under it is no outermost call. An endpoint of one's
    /// own says no -- its calls are opened as before.
    template <typename Endpoint>
    [[nodiscard]] static bool
    a_call_is_open(Endpoint &ep) noexcept {
        if constexpr (detail::on_qbs_endpoint<Endpoint>)
            return static_cast<detail::endpoint_of<Endpoint> &>(ep)._call_depth > 0;
        else
            return false;
    }

    /// The program's code -- a session's handler or destructor, a creation hook, an override of the facade's, what a
    /// facade of one's own hands in --, run under a frame of the endpoint that ends as it returns: the endpoint destroyed
    /// by that code stops the process there, before the registry or anything of the endpoint is read (Huly QB-1284).
    template <typename Call>
    static decltype(auto)
    under_a_frame(io_handler &self, Call &&call) {
        [[maybe_unused]] const auto frame = frame_of_the_endpoint(self);
        return std::forward<Call>(call)();
    }

    /// A callable of the program, each of its calls under a frame (`under_a_frame()`).
    template <typename Call>
    struct framed_callable {
        io_handler &registry;
        Call       &call;

        template <typename... Args>
        decltype(auto)
        operator()(Args &&...args) {
            return under_a_frame(registry, [&]() -> decltype(auto) { return call(std::forward<Args>(args)...); });
        }
    };

    template <typename Call>
    [[nodiscard]] static framed_callable<Call>
    framed_call(io_handler &self, Call &call) noexcept {
        return {self, call};
    }

    /// A chunk of a session's output handed to `send`, under a frame -- but for the endpoint's own (`sends_itself`).
    template <typename Send>
    static void
    send_under_a_frame(io_handler &self, Send &send, StreamSession &session, std::span<const std::byte> chunk) {
        const auto sent = [&] {
            send(detail::session_part(session).connection_id(), detail::session_part(session).id(), chunk, false);
        };
        if constexpr (sends_itself<std::remove_cvref_t<Send>>::value)
            sent();
        else
            under_a_frame(self, sent);
    }

    /// The registry lets a session go, under a frame: the table's erase takes its entry out, then destroys the owner -- the
    /// last one's release runs the session's destructor, the program's code -- and reads nothing of the table after it.
    /// It answers no position: the entry after this one is where the table would look for it, slot by slot, and where a
    /// destructor may no longer leave it.
    static void
    let_go(io_handler &self, typename session_map_t::iterator at) noexcept {
        if (owned_elsewhere(self, at->second)) [[unlikely]]
            may_outlive(self, *at->second);
        under_a_frame(self, [&]() noexcept { erase_indexed_(self, at); });
    }

    /// Every session of the registry let go, the streams it remembers as ended and the sessions taken out of it forgotten.
    /// The table leaves the registry whole first, as at its end (`end_()`), then each session is released under a frame
    /// of its own: a destructor -- the program's code -- finds a registry with no session, nothing it does to it reaches
    /// the table that is walked, and a session it admits outlives the call. Nothing is allocated. The registry then takes
    /// its table's room back, if it is still there -- a frame of the clear hears its end -- and holds no session: the next
    /// one finds the room, as after a table's own clear(), and a clear of `sessions()` this one runs under goes on walking
    /// the slots it holds.
    static void
    let_go_every_session(io_handler &self) noexcept {
        if (self.qb_registry_._handed_out || owns_itself()) [[unlikely]]
            for (auto const &[key, session] : self._sessions)
                if (owned_elsewhere(self, session))
                    may_outlive(self, *session);
        self.qb_registry_._index.reset(); // made again by the next close of a connection in a table that large
        self.qb_registry_._ended_streams.clear();
        self.qb_registry_._taken_out.clear();
        if (self._sessions.empty())
            return; // its slots are kept
        session_map_t                      leaving{std::move(self._sessions)};
        const detail::disposal<io_handler> clearing{self};
        for (auto &[key, session] : leaving)
            release_under_a_frame(self, std::move(session));
        if (clearing.registry && self._sessions.empty()) {
            leaving.clear();
            self._sessions.swap(leaving);
        }
    }

    /// An owner of a session released under a frame of the endpoint: the session's destructor when it was the last.
    static void
    release_under_a_frame(io_handler &self, std::shared_ptr<StreamSession> &&session) noexcept {
        std::shared_ptr<StreamSession> last = std::move(session);
        under_a_frame(self, [&last]() noexcept { last.reset(); });
    }

    /// The facade told that a session it served was disposed of: its own form, or an override of the program's.
    static void
    tell_disconnected(io_handler &self, stream_key const &key) {
        under_a_frame(self, [&] { told_disposed(self, key); }); // the override, until the registry ends
    }

    /// A session kept alive across the program's code, its owner released at the end of its scope under a frame of the
    /// endpoint (`release_under_a_frame()`): the facade's work after it reads nothing of a destroyed endpoint.
    class kept_session {
    public:
        kept_session(io_handler &registry, std::shared_ptr<StreamSession> session) noexcept
            : _registry(registry)
            , _session(std::move(session)) {}
        kept_session(kept_session const &)            = delete;
        kept_session &operator=(kept_session const &) = delete;
        ~kept_session() {
            release_under_a_frame(_registry, std::move(_session));
        }
        [[nodiscard]] std::shared_ptr<StreamSession> const &
        shared() const noexcept {
            return _session;
        }
        /// The session, when the registry still holds it -- else nullptr. A type of one's own owes no credit: nothing of
        /// the program ran since the admission returned it, and the ids it says, if any, may be others than its key's.
        [[nodiscard]] StreamSession *
        still_registered() const noexcept {
            if constexpr (tracks_stream())
                return _session && held(_registry, *_session) == _session ? _session.get() : nullptr;
            else
                return _session.get();
        }

    private:
        io_handler                    &_registry;
        std::shared_ptr<StreamSession> _session;
    };

    // The keys the three tables took in, by connection: what a connection's close reads in a large table
    // (close_in_a_large_table_()). Each is in a place of one array; an admission writes its key in the next free place and
    // links nothing, the next close chains what was written since the last one. There is none until closes of small
    // connections in a table of `indexed_from_slots` slots pay for it: any other registry pays one test.
    struct key_place {
        std::uint64_t connection_id;
        std::uint64_t stream_id;
        key_place    *next; ///< chained: the next of its chain. Free: the next free one, nullptr for the one after it.
                            ///< The last place is its own next: written over once no other is free, never chained.
    };
    struct key_index {
        std::unique_ptr<key_place[]>   places;
        std::unique_ptr<key_place *[]> chains;
        unsigned                       shift = 0; ///< a connection's chain: the high bits of its hash

        key_place  *next_place = nullptr; ///< the next free place
        key_place  *unchained  = nullptr; ///< the first place written since the last close
        std::size_t slots      = 0;       ///< the sessions' table's when it was made
        std::size_t sessions   = 0;       ///< the chained keys of sessions, less the sessions gone
        bool        served     = false;   ///< whether a close went by it since it was made

        [[nodiscard]] key_place *&
        chain_of(std::uint64_t connection_id) noexcept {
            return chains[chain_at(connection_id, shift)];
        }
        [[nodiscard]] static std::size_t
        chain_at(std::uint64_t connection_id, unsigned shift) noexcept {
            return static_cast<std::size_t>((connection_id * 0x9E3779B97F4A7C15ull) >> shift);
        }
    };
    std::unique_ptr<key_index> _index;
    /// A connection's close letting several sessions go. An admission from a destructor it runs lists for it the sessions
    /// it has left, before the new one is in the table: they go by their keys, the new one outlives the close. The
    /// registry holds the innermost; one that begins under it lists for it, and keeps its record until its own end.
    struct open_close {
        void const    *slots         = nullptr; ///< with none open, nullptr; the table's slots as it found them; once listed, the registry
        std::uint64_t  connection_id = 0;
        std::size_t    left          = 0;       ///< once listed: how many it has left
        std::uint64_t *ids           = nullptr; ///< once listed: their stream ids, nullptr with no room for them
    } _closing;                                 ///< open and listed for good once the registry ends
    std::uint32_t _closes     = 0;              ///< the closes that went by an index
    std::uint8_t  _walks      = 1;              ///< the closes that still walk a large table before one makes an index
    std::uint8_t  _more_walks = 1;              ///< as many the next time: doubled by an index that served no close
    bool          _ending     = false;          ///< end_() began
    /// Whether the program was ever given an owner of a session, or the table: with none given, a session let go has no
    /// owner but the calls of the registry on the stack, and nothing is asked of it.
    mutable bool _handed_out = false;
    /// The owners of no session an admission refused answers with, never destroyed: a registry may outlive the statics.
    union no_owner {
        std::shared_ptr<StreamSession> owner;
        constexpr no_owner() noexcept
            : owner{} {}
        constexpr ~no_owner() {}
    };
    struct no_owners {
        no_owner refused; ///< whoever admits the stream resets it
        no_owner closed;  ///< nothing of it is left to reset (`closed_as_made_()`): in one object, their addresses differ
    };
    static inline constinit const no_owners nobody{};
    detail::disposal<io_handler>           *_disposing = nullptr;

    /// The slots of the table from which a connection's close goes by an index: the first number whose shortest walk costs
    /// twice a close by the index. Below it a close walks, and costs no more than 3.3.0's. Measured at -O3 on arm64, in
    /// instructions outside the allocator, a connection of 4 streams in a table that 16 other sessions are left in: 256
    /// slots, 927 by a walk and 717 by the index with Apple clang, 929 and 659 with g++ 16; 512 slots, 1 439 and 718,
    /// 1 441 and 664; 3.3.0's own there, 1 586 and 1 649.
    static constexpr std::size_t indexed_from_slots = 512;
    /// What a walk of the sessions' table reads, in slots, 2.2 to 2.7 instructions each: an entry is read for two of them.
    [[nodiscard]] static std::size_t
    walked_(io_handler const &self) noexcept {
        return self._sessions.bucket_count() + 2 * self._sessions.size();
    }
    /// What a close by the index costs over a walk, in slots walked: for each id it takes (131 to 137 instructions, where
    /// the walk lets a session go for 51 to 59), and for each key written since the last close (17 to 22). A close by the
    /// index that comes to cost the walk leaves the table to it.
    static constexpr std::size_t slots_an_id = 40, slots_a_key = 12;
    static constexpr unsigned    most_walks = 64; ///< `_more_walks` doubles up to this
    /// The most sessions of a connection a close by the index lets go for less than a walk, their keys written before it.
    [[nodiscard]] static std::size_t
    few_(io_handler const &self) noexcept {
        return walked_(self) / (slots_an_id + slots_a_key);
    }

    /// Written in the next free place, when there is an index. With none free it goes to the last one, listed nowhere, and
    /// the next close makes the index again (`no_place_left_()`).
    QB_GNU_ALWAYS_INLINE static void
    place_(io_handler &self, stream_key const &key) noexcept {
        if (self.qb_registry_._index) {
            key_place *const at                  = self.qb_registry_._index->next_place;
            at->connection_id                    = key.connection_id;
            at->stream_id                        = key.stream_id;
            self.qb_registry_._index->next_place = after_(at);
        }
    }
    [[nodiscard]] static key_place *
    after_(key_place *at) noexcept {
        return at->next ? at->next : at + 1;
    }
    /// Whether the next place is the last one: a key written there since is lost, the index may not list them all. The
    /// count of its sessions does not tell: one taken out through sessions() makes up for one lost.
    [[nodiscard]] static bool
    no_place_left_(io_handler const &self) noexcept {
        return self.qb_registry_._index->next_place->next == self.qb_registry_._index->next_place;
    }

    /// A key the ended streams or the sessions taken out took in: placed, and no session the index counts.
    static void
    index_if_new_(io_handler &self, stream_key const &key, bool taken_in) noexcept {
        if (taken_in && self.qb_registry_._index) {
            place_(self, key);
            --self.qb_registry_._index->sessions;
        }
    }

    template <typename Owner>
    static std::pair<typename session_map_t::iterator, bool>
    emplace_indexed_(io_handler &self, stream_key const &key, Owner &&session) {
        auto placed = self._sessions.emplace(key, std::forward<Owner>(session));
        if (placed.second)
            place_(self, key);
        return placed;
    }

    static void
    erase_indexed_(io_handler &self, typename session_map_t::iterator at) noexcept {
        if (self.qb_registry_._index)
            --self.qb_registry_._index->sessions;
        static_cast<void>(self._sessions.erase(at)); // its position dropped unread: turned into an iterator, it reads slots
    }

    using slot_t  = decltype(std::declval<typename session_map_t::iterator>().current_bucket);
    using entry_t = decltype(std::declval<typename session_map_t::iterator>().current_element);

    /// The first session of a connection from an entry on, in the table's order: the rest of the entry's chain, then the
    /// slots under its own, descending, each one's chain from its head. With no entry, from the slot under. `slot` becomes
    /// the one found. `none` is the slot before the first, the table's end, never empty: reached, there is none, false.
    [[nodiscard]] QB_GNU_ALWAYS_INLINE static bool
    find_from_(entry_t &entry, slot_t &slot, slot_t none, std::uint64_t connection_id) noexcept {
        while (true) {
            if (entry) {
                if (entry->value.first.connection_id == connection_id)
                    return true;
                if (entry = entry->next; entry)
                    continue;
            }
            do
                entry = *--slot;
            while (!entry);
            if (slot == none)
                return false;
        }
    }

    /// The sessions of a connection let go where the table has them, in its order. The only one goes once the walk is
    /// over. Of several, no place is held across a release: the walk goes on from the slot of the next one, read again
    /// from its head. The rest go by their keys when a destructor admitted a session, or changed the number of slots
    /// through sessions(). One a destructor put in through sessions() under the connection may go with them.
    /// No index is told: there is none then, but one left by a table replaced through sessions(), and the next close by it
    /// finds that it counts other sessions than the table holds.
    QB_GNU_ALWAYS_INLINE static void
    let_go_in_place_(io_handler &self, std::uint64_t connection_id) noexcept {
        const auto let_it_go = [&self](entry_t entry, slot_t slot) noexcept {
            set_stream_gone(*entry->value.second);
            if (owned_elsewhere(self, entry->value.second)) [[unlikely]]
                may_outlive(self, *entry->value.second);
            under_a_frame(self, [&]() noexcept { static_cast<void>(self._sessions.erase({entry, slot})); });
        };
        const auto none  = self._sessions.end().current_bucket;
        const auto slots = self._sessions.bucket_count();
        slot_t     slot  = none + slots;
        entry_t    entry = *slot;
        if (!find_from_(entry, slot, none, connection_id))
            return;
        slot_t  ahead = slot;
        entry_t next  = entry->next;
        if (!find_from_(next, ahead, none, connection_id)) {
            let_it_go(entry, slot);
            return;
        }
        if (self.qb_registry_._closing.slots) [[unlikely]] {
            close_under_another_(self, connection_id);
            return;
        }
        self.qb_registry_._closing.slots         = none + 1;
        self.qb_registry_._closing.connection_id = connection_id;
        auto left                                = self._sessions.size();
        let_it_go(entry, slot);
        for (slot = ahead;; let_it_go(entry, slot)) {
            if (int{self._sessions.end().current_bucket + 1 != self.qb_registry_._closing.slots} | int{self._sessions.bucket_count() != slots})
                [[unlikely]] {
                let_go_the_rest_(self);
                break;
            }
            // find_from_(), spelled out: a walk both compilers keep as short as 3.3.0's
            if (entry = *slot; entry) {
                if (--left == 0) // a destructor puts its session back, through sessions()
                    break;
            } else {
                do
                    entry = *--slot;
                while (!entry);
                if (slot == none)
                    break;
            }
            while (entry->value.first.connection_id != connection_id) {
                if (entry = entry->next; entry)
                    continue;
                do
                    entry = *--slot;
                while (!entry);
                if (slot == none) {
                    entry = nullptr;
                    break;
                }
            }
            if (!entry)
                break;
        }
        self.qb_registry_._closing.slots = nullptr;
    }
    /// The same from a destructor another close runs, or the registry's end.
    QB_NOINLINE QB_COLD static void
    close_under_another_(io_handler &self, std::uint64_t connection_id) noexcept {
        list_for_the_close_(self);
        const open_close outer = std::exchange(self.qb_registry_._closing, open_close{});
        let_go_in_place_(self, connection_id);
        self.qb_registry_._closing = outer;
    }

    /// What the open close has left, listed: a session is about to be admitted, or another close to begin.
    QB_NOINLINE QB_COLD static void
    list_for_the_close_(io_handler &self) noexcept {
        if (self.qb_registry_._closing.slots == std::addressof(self))
            return;
        self.qb_registry_._closing.slots = std::addressof(self);
        self.qb_registry_._closing.left  = 0;
        for (auto const &[key, session] : self._sessions)
            self.qb_registry_._closing.left += key.connection_id == self.qb_registry_._closing.connection_id;
        self.qb_registry_._closing.ids = new (std::nothrow) std::uint64_t[self.qb_registry_._closing.left];
        std::uint64_t *at              = self.qb_registry_._closing.ids;
        if (at)
            for (auto const &[key, session] : self._sessions)
                if (key.connection_id == self.qb_registry_._closing.connection_id)
                    *at++ = key.stream_id;
    }

    /// The sessions the open close has left, each looked up and let go by its key. With no room for their ids, the first
    /// of the connection in the table, as many times as they were.
    QB_NOINLINE QB_COLD static void
    let_go_the_rest_(io_handler &self) noexcept {
        list_for_the_close_(self);
        const auto [slots, connection_id, left, listed] = self.qb_registry_._closing;
        const std::unique_ptr<std::uint64_t[]> ids{listed};
        for (std::size_t i = 0; i < left; ++i) {
            if (ids) {
                let_go_closed_(self, {connection_id, ids[i]});
                continue;
            }
            const auto none  = self._sessions.end().current_bucket;
            slot_t     slot  = none + self._sessions.bucket_count();
            entry_t    entry = *slot;
            if (!find_from_(entry, slot, none, connection_id))
                return;
            set_stream_gone(*entry->value.second);
            let_go(self, {entry, slot});
        }
    }
    static void
    let_go_closed_(io_handler &self, stream_key const &key) noexcept {
        if (const auto at = self._sessions.find(key); at != self._sessions.end()) {
            set_stream_gone(*at->second);
            let_go(self, at);
        }
    }

    /// The ended streams and the sessions taken out of a connection cleared, in a walk of each table that holds any.
    static void
    clear_walked_entries_(io_handler &self, std::uint64_t connection_id) noexcept {
        if (!self.qb_registry_._ended_streams.empty()) {
            for (auto it = self.qb_registry_._ended_streams.begin(); it != self.qb_registry_._ended_streams.end();) {
                if (it->first.connection_id == connection_id)
                    it = self.qb_registry_._ended_streams.erase(it);
                else
                    ++it;
            }
        }
        if constexpr (tracks_stream()) {
            if (self.qb_registry_._taken_out.empty())
                return;
            for (auto it = self.qb_registry_._taken_out.begin(); it != self.qb_registry_._taken_out.end();) {
                if (it->first.connection_id == connection_id) {
                    tell_taken_out_gone_(self, it->second);
                    it = self.qb_registry_._taken_out.erase(it);
                } else
                    ++it;
            }
        }
    }
    static void
    tell_taken_out_gone_(io_handler &self, taken_out const &taken) noexcept {
        if (const auto session = taken.session.lock()) {
            set_stream_gone(*session);
            untrack_notice(self, *session);
        }
    }
    /// The keys of the sessions taken out that left their streams unended, in one walk of the table (settle_taken_out()).
    [[nodiscard]] static std::vector<stream_key>
    taken_out_left_unended_(io_handler &self) noexcept {
        std::vector<stream_key> left;
        try {
            for (auto const &[key, taken] : self.qb_registry_._taken_out)
                if (left_unended(taken))
                    left.push_back(key);
        } catch (...) {
            ++*self.qb_registry_._taken_out_deaths; // the list could not be made whole: the next drain settles again
        }
        return left;
    }

    /// The registry's end, from a destructor's body -- `endpoint_with_sessions`'s, else its own (Huly QB-1284): every
    /// session let go while its members live, nothing taken in after. They die after its own body, `_sessions` -- the
    /// first declared -- last: a session the table let go there ran its destructor, the program's code, after the
    /// sessions taken out and the ended streams had died, and one that took a sibling out or registered a session read
    /// them freed. The table leaves the registry whole, then lets them go, in 3.3.0's order: a destructor finds a
    /// registry with no session, and nothing it does to `sessions()` -- one put in, a clear, another table in its place --
    /// reaches the table whose slots are walked. An admission is refused from here on -- `registerSession()` and
    /// `register_stream_session()`, the facades' `__open_stream_session__()` and the data for a new stream answer nullptr for
    /// a key not registered, nothing constructed --, and what a destructor puts in through the mutable `sessions()` goes
    /// the same way, once more. A session taken out is not kept (`remember_taken_out()` is not reached), and nothing is
    /// allocated here.
    /// A session is released with no frame of the endpoint, which a frame cannot protect here. Where the registry takes
    /// frames, its endpoint is its derived class (or a base of it), so a base subobject of the object being destroyed:
    /// its destruction has begun, and only that destruction ends the endpoint. A session's destructor that destroyed it
    /// again -- the owner deleted a second time, or its destructor called -- is a double destruction, undefined before
    /// any frame is read: the object's own parts already died, and its storage is freed under the destructors still
    /// running. And a frame needs a live endpoint: a class that derives from the registry before its endpoint has
    /// destroyed the endpoint by now -- a frame would be written into it -- where the defaulted destructor of 3.3.0 read
    /// nothing of it.
    static void
    end_(io_handler &self) noexcept {
        // A callback can destroy its facade. Detach the frames before they return to a dead registry.
        for (auto *caller = self.qb_registry_._disposing; caller; caller = caller->previous)
            caller->registry = nullptr;
        self.qb_registry_._ending        = true;
        self.qb_registry_._closing.slots = std::addressof(self);
        for (int walk = 0; walk < 2 && !self._sessions.empty(); ++walk) {
            if (self.qb_registry_._handed_out || owns_itself()) [[unlikely]]
                end_those_owned_elsewhere(self);
            static_cast<void>(session_map_t{std::move(self._sessions)});
        }
    }

    // What a disposal left at a hand-over (Huly QB-1283).

    /// A session its hand-over found disposed of (`detail::stream_end::gone`), still the registry's, its stream not remembered
    /// as ended: disposed of outside its end -- a `dispose()` the registry was not told of: a session with no server
    /// hands nothing back, a type of one's own --, its stream left unended. It is ended as every stream a disposal left
    /// unended (`feed_session()`, `abandon_taken_out()`): the session forgotten, the stream remembered as ended --
    /// `finished` when its FIN left, else `reset` and reset with code 1 --, and what its input held given back after
    /// the reset, unless a read on the stack gives it back or it was given back already. A session its end disposed of
    /// had its stream marked first, and one the registry let go is not its to end: `gone`, nothing done. Returns
    /// `ended` when it reset the stream, else `gone`. The caller holds the session.
    template <typename Endpoint, typename Credit>
    static detail::stream_end
    end_what_a_disposal_left(io_handler &self, Endpoint &ep, StreamSession &session, std::uint64_t connection_id, std::uint64_t stream_id,
                             Credit &credit) {
        const stream_key key{connection_id, stream_id};
        const auto       at = self._sessions.find(key);
        if (at == self._sessions.end() || at->second.get() != std::addressof(session) || self.__is_ended_stream__(connection_id, stream_id))
            return detail::stream_end::gone;
        std::size_t unread = unread_of(self, session); // none while a read of it is on the stack
        if constexpr (tracks_stream()) {
            if (std::exchange(tracked(session).qb_buffered_io_._input_returned, true))
                unread = 0; // given back already, at a hand-over before
        }
        const bool finished = fin_left(session);
        let_go(self, at);
        mark_ended(self, key, finished ? ended_stream::finished : ended_stream::reset);
        end_then_give(
            [&] {
                if (!finished)
                    ep.reset_stream(connection_id, stream_id, 1);
            },
            [&] {
                if (unread > 0)
                    credit(connection_id, stream_id, unread);
            });
        return finished ? detail::stream_end::gone : detail::stream_end::ended;
    }

    /// Whether the session ended under the send of its hand-over that just returned -- a handler that send's drain ran made its
    /// `disconnect()`, or threw --, its own protocol aside: one that ended so is delivered. It ends then as when it had ended
    /// before the hand-over: what is left of its output is dropped, no on(event::eos) is told, its stream is to be reset
    /// (Huly QB-1419). Asked after each send: one read of the session.
    QB_GNU_ALWAYS_INLINE static bool
    ended_under_its_send(StreamSession &session) noexcept {
        return reason_of(session) != 0 && !ended_by_its_protocol(session);
    }

    // A session held across its hand-over, and the class that ends the registry before its endpoint (Huly QB-1284). At
    // the end of the class: the lines other repositories cite above it do not move.

    /// `hand_over_what_it_holds()` of a session held across it: its owner is released under a frame of the endpoint as
    /// the hand-over returns or throws (`kept_session`). The last owner's release runs the session's destructor, the
    /// program's code: the caller reads the endpoint and the registry after that destructor, never across it -- an
    /// endpoint it destroyed stops the process at that frame, a transport it ended is read as ended.
    template <typename Endpoint>
    [[nodiscard]] static detail::stream_end
    hand_over_kept(io_handler &self, Endpoint &ep, std::shared_ptr<StreamSession> session, bool server_role) {
        const kept_session held{self, std::move(session)};
        return hand_over_what_it_holds(self, ep, *held.shared(), server_role);
    }

    /// A session's disposal told to the facade: the form the program's class declares, if any -- and the registry's
    /// own once the registry ends, the program's class being destroyed by then.
    static void
    told_disposed(io_handler &self, stream_key const &key) {
        if (self.qb_registry_._ending)
            self.disconnected(key.connection_id, key.stream_id);
        else
            static_cast<Derived &>(self).disconnected(key.connection_id, key.stream_id);
    }

    /// The form the program's class declares threw as it was told a session's disposal: called from the `catch (...)` that
    /// contains the exception, `caller` still open. Logged as a teardown hook's, and the session `caller` names let go by
    /// the registry's own form, if the registry still holds it (Huly QB-1352). A registry that ended under it is not read.
    QB_NOINLINE QB_COLD static void
    let_go_of_the_disposed(detail::disposal<io_handler> const &caller) noexcept {
        if (!caller.registry) {
            qb::io::async::detail::log_handler_exception("a QUIC server's disconnected()",
                                                         "its server was destroyed by it: nothing of the server is read");
            return;
        }
        qb::io::async::detail::log_handler_exception("a QUIC server's disconnected()", "the stream session leaves its registry");
        caller.registry->disconnected(caller.connection_id, caller.stream_id);
    }

    // A connection's close in a large table (clearSessions(std::uint64_t), Huly QB-1284).

    /// clearSessions(std::uint64_t) in a table of `indexed_from_slots` slots or more: by the index when there is one, else
    /// in place. The first closes that let few sessions go walk the table (`_walks`), the next one makes the index: the
    /// walk and a half it costs is paid back by the first close it serves. A program whose connections hold a large part
    /// of the table's sessions has none; one whose connections go through so many streams, or whose table grows so fast,
    /// that the index serves no close makes one ever more rarely. A registry that ends makes none. The answer is true,
    /// the close made: tested by the caller, it leaves that function's own walk as short on both compilers as it is
    /// without this call.
    [[nodiscard]] QB_NOINLINE static bool
    close_in_a_large_table_(io_handler &self, std::uint64_t connection_id) noexcept {
        if ((self.qb_registry_._index || self.qb_registry_._walks == 0) && !self.qb_registry_._ending && close_by_index_(self, connection_id))
            return true;
        const auto held = self._sessions.size();
        const auto few  = few_(self);
        let_go_in_place_(self, connection_id);
        clear_walked_entries_(self, connection_id);
        if (self.qb_registry_._walks > 0 && held <= self._sessions.size() + few)
            --self.qb_registry_._walks;
        return true;
    }

    /// Stream ids a close took, by value: the first ones on the stack, any more in a vector.
    class taken_ids {
    public:
        void
        push(std::uint64_t stream_id) {
            if (_size < few)
                _first[_size] = stream_id;
            else
                _rest.push_back(stream_id);
            ++_size;
        }
        [[nodiscard]] std::size_t
        size() const noexcept {
            return _size;
        }
        [[nodiscard]] std::uint64_t
        operator[](std::size_t at) const noexcept {
            return at < few ? _first[at] : _rest[at - few];
        }

    private:
        static constexpr std::size_t few   = 64;
        std::size_t                  _size = 0;
        std::uint64_t                _first[few]; // written before it is read
        std::vector<std::uint64_t>   _rest;
    };

    /// The places written since the last close, each put first in its connection's chain. Answers false, some of them left
    /// aside, when they cost more than `walk` slots, which are counted down.
    [[nodiscard]] static bool
    chain_places_(io_handler &self, std::size_t &walk) noexcept {
        for (key_place *at = self.qb_registry_._index->unchained; at != self.qb_registry_._index->next_place;) {
            if (walk < slots_a_key) [[unlikely]]
                return false;
            walk -= slots_a_key;
            key_place *const next  = after_(at);
            key_place      *&chain = self.qb_registry_._index->chain_of(at->connection_id);
            at->next               = chain;
            chain                  = at;
            ++self.qb_registry_._index->sessions;
            at = next;
        }
        self.qb_registry_._index->unchained = self.qb_registry_._index->next_place;
        return true;
    }

    /// The connection's places, every one chained: their ids taken, the last listed first, the places free again. Answers
    /// false, some of them left, when they cost more than `walk` slots.
    [[nodiscard]] static bool
    take_places_(io_handler &self, std::uint64_t connection_id, taken_ids &streams, std::size_t walk) {
        for (key_place **link = &self.qb_registry_._index->chain_of(connection_id); key_place *const at = *link;) {
            if (at->connection_id != connection_id) {
                link = &at->next;
                continue;
            }
            if (walk < slots_an_id) [[unlikely]]
                return false;
            walk -= slots_an_id;
            streams.push(at->stream_id);
            *link                                = at->next;
            at->next                             = self.qb_registry_._index->next_place;
            self.qb_registry_._index->next_place = self.qb_registry_._index->unchained = at;
        }
        return true;
    }

    /// An index made in one walk of each table, the ids of the connection that closes taken aside. It has room for the
    /// keys the tables hold and half as many more as the sessions' table has slots: that many admissions pay the walk of
    /// the close that makes it again once they filled it. Answers false, and makes none, when the connection has too many
    /// sessions for a close by the index (`few_()`).
    [[nodiscard]] static bool
    make_index_(io_handler &self, std::uint64_t connection_id, taken_ids &streams) {
        self.qb_registry_._index.reset();
        const std::size_t slots = self._sessions.bucket_count();
        const std::size_t held  = self._sessions.size() + self.qb_registry_._ended_streams.size() + self.qb_registry_._taken_out.size();
        const std::size_t free  = slots / 2 + 1; // and the last one
        const std::size_t few   = few_(self);
        auto              made  = std::make_unique<key_index>();
        made->places            = std::make_unique_for_overwrite<key_place[]>(held + free);
        made->chains            = std::make_unique<key_place *[]>(std::bit_ceil(slots));
        made->shift             = static_cast<unsigned>(64 - std::bit_width(std::bit_ceil(slots) - 1));
        made->slots             = slots;
        made->sessions          = self._sessions.size();
        key_place *at           = made->places.get();
        const auto list         = [&at, &streams, connection_id, chains = made->chains.get(), shift = made->shift](stream_key const &key) {
            if (key.connection_id == connection_id) [[unlikely]] {
                streams.push(key.stream_id);
                return false;
            }
            key_place *&chain = chains[key_index::chain_at(key.connection_id, shift)];
            *at               = {key.connection_id, key.stream_id, chain};
            chain             = at++;
            return true;
        };
        for (auto const &[key, session] : self._sessions)
            if (!list(key) && streams.size() > few) [[unlikely]]
                return false;
        for (auto const &[key, how] : self.qb_registry_._ended_streams)
            list(key);
        for (auto const &[key, taken] : self.qb_registry_._taken_out)
            list(key);
        key_place *const last = made->places.get() + held + free - 1;
        std::memset(static_cast<void *>(at), 0, static_cast<std::size_t>(last - at) * sizeof(key_place));
        last->next      = last;
        made->unchained = made->next_place = at;
        self.qb_registry_._index           = std::move(made);
        return true;
    }

    /// clearSessions(std::uint64_t) by the index: the connection's stream ids taken from it, then each looked up in the
    /// sessions, in the order they were listed, then in the ended streams and the sessions taken out. The index is made
    /// here when there is none. One with no place left, made for a table of other slots, or that counts other than the
    /// sessions the table holds -- some were put in or taken out through the mutable sessions() -- is made again when it
    /// served a close, else dropped; one whose keys to read cost more than a walk is dropped. Its limit: a session put
    /// in and another taken out through sessions() keep the count, and the close of the one put in's connection leaves it
    /// registered. A table never gives its slots back: the index stays once the sessions are gone, until clearSessions()
    /// -- the walk it saves is of slots. Answers false, nothing let go, when the close is to walk: no index left, or no
    /// memory for the ids or a new one.
    [[nodiscard]] QB_NOINLINE static bool
    close_by_index_(io_handler &self, std::uint64_t connection_id) noexcept {
        taken_ids streams;
        bool      last_first = false;
        try {
            std::size_t walk = walked_(self);
            bool        pays = !self.qb_registry_._index || chain_places_(self, walk);
            if (self.qb_registry_._index && pays && !no_place_left_(self) && self.qb_registry_._index->slots == self._sessions.bucket_count()
                && self.qb_registry_._index->sessions == self._sessions.size()) [[likely]] {
                pays       = take_places_(self, connection_id, streams, walk);
                last_first = true;
            } else if (pays && (!self.qb_registry_._index || self.qb_registry_._index->served))
                pays = make_index_(self, connection_id, streams);
            else
                pays = false;
            if (!pays) [[unlikely]] {
                self.qb_registry_._walks = self.qb_registry_._more_walks =
                    self.qb_registry_._index && self.qb_registry_._index->served
                        ? 1
                        : static_cast<std::uint8_t>(std::min(2u * self.qb_registry_._more_walks, most_walks));
                self.qb_registry_._index.reset();
                return false;
            }
        } catch (...) {
            self.qb_registry_._index.reset();
            return false;
        }
        self.qb_registry_._index->served = last_first;
        const auto *mark                 = self.qb_registry_._index->next_place;
        const auto  closes               = ++self.qb_registry_._closes;
        if (self.qb_registry_._closing.slots) [[unlikely]]
            list_for_the_close_(self);
        const open_close outer =
            std::exchange(self.qb_registry_._closing, {self._sessions.end().current_bucket + 1, connection_id, 0, nullptr});
        for (std::size_t i = 0, count = streams.size(); i < count; ++i) {
            let_go_closed_(self, {connection_id, streams[last_first ? count - 1 - i : i]});
            if (self.qb_registry_._closing.slots == std::addressof(self)) [[unlikely]] {
                let_go_the_rest_(self);
                break;
            }
        }
        self.qb_registry_._closing = outer;
        // The destructors may have listed keys -- a session admitted, a stream ended, a sibling taken out --, or closed
        // other connections: what they listed under this one is cleared with the rest, but for the sessions they admitted.
        taken_ids later;
        if (!self.qb_registry_._index || self.qb_registry_._index->next_place != mark || self.qb_registry_._closes != closes) [[unlikely]] {
            if (!list_later_(self, connection_id, later)) {
                clear_walked_entries_(self, connection_id);
                return true;
            }
        }
        if (!self.qb_registry_._ended_streams.empty() || !self.qb_registry_._taken_out.empty()) {
            for (auto const *ids : {&streams, &later})
                for (std::size_t i = 0; i < ids->size(); ++i)
                    self.qb_registry_._ended_streams.erase(stream_key{connection_id, (*ids)[i]});
            for (auto const *ids : {&streams, &later}) {
                for (std::size_t i = 0; i < ids->size(); ++i) {
                    if (const auto at = self.qb_registry_._taken_out.find({connection_id, (*ids)[i]});
                        at != self.qb_registry_._taken_out.end()) {
                        tell_taken_out_gone_(self, at->second);
                        static_cast<void>(self.qb_registry_._taken_out.erase(at));
                    }
                }
            }
        }
        return true;
    }

    /// The ids listed under a connection while it closed, taken; those of sessions, admitted meanwhile, listed again.
    /// Answers false when the index does not know them all.
    [[nodiscard]] QB_NOINLINE QB_COLD static bool
    list_later_(io_handler &self, std::uint64_t connection_id, taken_ids &later) noexcept {
        if (!self.qb_registry_._index)
            return false;
        std::size_t any = std::numeric_limits<std::size_t>::max(); // however many
        static_cast<void>(chain_places_(self, any));
        if (no_place_left_(self))
            return false;
        try {
            static_cast<void>(take_places_(self, connection_id, later, any));
        } catch (...) {
            self.qb_registry_._index.reset();
            return false;
        }
        for (std::size_t i = later.size(); i-- > 0;)
            if (const stream_key key{connection_id, later[i]}; self._sessions.contains(key))
                index_if_new_(self, key, true);
        return true;
    }

    // A stream that closes under the making of its own session: its constructor, its creation hook (Huly QB-1284, QB-1382).

    /// A stream's close, told to the makings on the stack that run for it (`feed_frame::opening`). Not the close of
    /// one half: the other's is still to come.
    QB_NOINLINE QB_COLD static void
    closes_under_its_making(io_handler &self, event::stream_closed const &ev, bool whole) noexcept {
        if (!whole)
            return;
        const stream_key key{ev.connection_id, ev.id};
        for (auto *frame = self.qb_registry_._feeding; frame; frame = frame->prev)
            if (frame->opening && frame->opening->key == key)
                frame->forgotten = true;
    }
    /// The sessions of a connection, or of every one (nullptr), cleared: told to the makings on the stack that run for a
    /// stream of it (`opened_stream`).
    QB_GNU_ALWAYS_INLINE static void
    cleared_under_a_making_(io_handler &self, std::uint64_t const *connection_id) noexcept {
        if (self.qb_registry_._feeding) [[unlikely]]
            tell_the_makings_cleared_(self, connection_id);
    }
    QB_NOINLINE QB_COLD static void
    tell_the_makings_cleared_(io_handler &self, std::uint64_t const *connection_id) noexcept {
        for (auto *frame = self.qb_registry_._feeding; frame; frame = frame->prev)
            if (frame->opening && (!connection_id || frame->opening->key.connection_id == *connection_id))
                frame->opening->cleared = true;
    }
    /// The session of a stream the application opened, and whether its stream is to be reset: refused, or lost since, and not
    /// closed already as its session was made (Huly QB-1382).
    struct opened {
        StreamSession *session;
        bool           resets;
    };
    /// `registerSession()` for that stream. What a session taken out of it owed is given back once the new one is
    /// registered, as there: outside a dispatch that credit drains the endpoint's events.
    template <typename Endpoint>
    [[nodiscard]] QB_GNU_ALWAYS_INLINE static opened
    admit_opened(io_handler &self, std::uint64_t connection_id, std::uint64_t stream_id, its_transport<Endpoint> const &here) {
        std::uint64_t  owed     = 0;
        decltype(auto) admitted = admit_session(self, connection_id, stream_id, owed, here);
        const bool     resets   = !admitted && !closed_as_made_(admitted);
        if constexpr (tracks_stream()) {
            if (owed > 0) [[unlikely]]
                return credit_opened(self, connection_id, stream_id, owed, admitted, resets, here);
        }
        return {admitted.get(), resets}; // the registry's: nothing of the program ran since
    }
    /// The credit owed on a stream just opened, then what its drain left of the stream. A refusal was marked before it, and
    /// its stream is reset unless it closed whole there (Huly QB-1382). A session the drain took out leaves its stream
    /// refused, marked now; one whose stream closed whole there, or is another session's by now, leaves nothing to mark nor
    /// to reset. Only qb's own sessions owe: each knows whether its stream is gone (`stream_gone()`). A credit that throws leaves
    /// the same to do: the stream to be reset is reset here, before the exception goes on past the open that would have.
    template <typename Endpoint>
    [[nodiscard]] QB_NOINLINE QB_COLD static opened
    credit_opened(io_handler &self, std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t owed,
                  std::shared_ptr<StreamSession> session, bool resets, its_transport<Endpoint> const &here) {
        const stream_key   key{connection_id, stream_id};
        const kept_session admitted{self, std::move(session)}; // released under a frame
        const making_frame crediting{self, key};               // told the stream's whole close
        const auto         left = [&]() -> opened {
            if (!admitted.shared())
                return {nullptr, resets && !crediting.forgotten()};
            if (auto *const registered = admitted.still_registered())
                return {registered, false};
            if (stream_gone(*admitted.shared()))
                return {nullptr, false};
            if (here()) {
                forget_taken_out(self, key, admitted.shared().get()); // as one its creation hook took out: refused, reset here alone
                mark_ended(self, key, ended_stream::reset);
            }
            return {nullptr, true};
        };
        if (here()) {
            try {
                give_back_through_facade(self, connection_id, stream_id, owed);
            } catch (...) {
                if (left().resets && here())
                    reset_as_the_credit_threw_(here.endpoint, key);
                throw;
            }
        }
        return left();
    }
    /// The reset of a stream whose credit just threw: that failure is the one that goes on, whatever this one meets.
    template <typename Endpoint>
    QB_NOINLINE QB_COLD static void
    reset_as_the_credit_threw_(Endpoint &ep, stream_key const &key) noexcept {
        try {
            ep.reset_stream(key.connection_id, key.stream_id, 1);
        } catch (...) {
            qb::io::async::detail::log_handler_exception("the reset of a QUIC stream refused as its credit threw",
                                                         "the credit's failure goes on; the stream closes with its connection");
        }
    }

    // A hand-over that gives all it gives, then tells what that brought (Huly QB-1284).

    /// Whether a session of this type is given, then told: one of qb's base, whose state a flag of its own says, with no
    /// `on(event::eos)` of its own to tell in the middle of its hand-over.
    [[nodiscard]] static constexpr bool
    told_last() noexcept {
        return tracks_stream() && gives_a_pipe() && !qb::has_on<StreamSession, qb::io::async::event::eos>;
    }
    /// The same, handed over to this endpoint: qb's own -- not a class derived from it, whose `send_stream_data()` may be the
    /// program's.
    template <typename Endpoint>
    [[nodiscard]] static constexpr bool
    tells_last() noexcept {
        if constexpr (detail::on_qbs_endpoint<Endpoint>)
            return std::is_same_v<Endpoint, detail::endpoint_of<Endpoint>> && told_last();
        else
            return false;
    }
    /// Asked for one event at a time: MSVC reads the same question under a fold as an error, not as a no.
    template <typename Facade, typename Event>
    static constexpr bool dispatches_by = requires { typename std::integral_constant<void (Facade::*)(Event const &), &Derived::dispatch>; };
    template <typename Facade, typename... Events>
    static constexpr bool dispatches_all_by = (dispatches_by<Facade, Events> && ...);
    /// Whether the program's class leaves a drain to one of qb's facades: its hook and its dispatches, the members its names
    /// find. A name of its own there, whatever it is and whoever may reach it, reads as one that replaces it. The facade comes
    /// first: no question of the other one, a class the program's is not made from, is asked.
    template <typename Facade>
    static constexpr bool drains_by = requires {
        requires std::is_base_of_v<Facade, Derived>;
        requires std::is_same_v<decltype(&Derived::after_dispatch_events), void (endpoint::*)()>;
        requires dispatches_all_by<Facade, event::connected, event::connection_closed, event::stream_started, event::stream_data,
                                   event::stream_data_acked, event::stream_closed, event::datagram, event::stream_limit_raised,
                                   event::peer_stop_sending, event::drained>;
    };
    /// Whether a drain runs the program's code from qb's facades alone, each of which says so first (`__tells__()`): the
    /// program's class replaces nothing of it, and the object is of that class, not of one derived from it, which may. The
    /// classes are compared by their type_info's address: two copies of one, in two libraries, read as two classes, which
    /// costs a search and nothing else.
    template <typename Endpoint>
    [[nodiscard]] QB_GNU_ALWAYS_INLINE static bool
    facades_tell_all(Endpoint const &ep) noexcept {
        if constexpr (drains_by<server<Derived, StreamSession>> || drains_by<connector<Derived, StreamSession>>)
            return std::is_final_v<Derived> || &typeid(ep) == &typeid(Derived);
        else
            return false;
    }
    /// The registry's record of a hand-over (`handed_over`) while it drains, taken back on every way out.
    class handing_over {
    public:
        QB_GNU_ALWAYS_INLINE
        handing_over(io_handler &registry, handed_over &hand_over) noexcept
            : _registry(registry)
            , _hand_over(hand_over) {
            // -Wdangling-pointer cannot see that the record is taken back on every way out (see feeding_scope).
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#endif
            registry.qb_registry_._in_eos = std::addressof(hand_over);
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic pop
#endif
        }
        handing_over(handing_over const &)            = delete;
        handing_over &operator=(handing_over const &) = delete;
        QB_GNU_ALWAYS_INLINE ~handing_over() {
            _registry.qb_registry_._in_eos = nullptr;
            if (told()) [[unlikely]]
                let_go_of_the_owner();
        }
        [[nodiscard]] bool
        told() const noexcept {
            return _hand_over.session == nullptr;
        }

    private:
        QB_NOINLINE QB_COLD void
        let_go_of_the_owner() {
            release_under_a_frame(_registry, std::move(_hand_over.owner)); // empty, but when the drain threw
            std::destroy_at(std::addressof(_hand_over.owner));
        }

        io_handler  &_registry;
        handed_over &_hand_over;
    };
    /// The first thing told under a hand-over: its session is there, untouched, and the registry's owner of it is taken.
    QB_NOINLINE QB_COLD static void
    keep_handed_over(io_handler &self) noexcept {
        auto *const hand_over = static_cast<handed_over *>(std::exchange(self.qb_registry_._in_eos, nullptr));
        std::construct_at(std::addressof(hand_over->owner), held(self, const_cast<StreamSession &>(*hand_over->session)));
        hand_over->session = nullptr;
    }
    /// Whether a hand-over of the session gives its output and nothing else: it goes on, its stream is its own, no FIN went
    /// out, and its protocol, when it has one, goes on.
    [[nodiscard]] QB_GNU_ALWAYS_INLINE static bool
    only_gives(StreamSession &session) noexcept {
        auto const &marks = tracked(session);
        if (!detail::state_of(session).is_connected() || marks._stream_gone || marks._fin_sent) [[unlikely]]
            return false;
        return detail::state_of(session).protocol() == the_sentinel || detail::state_of(session).protocol()->ok();
    }
    /// What a session with no protocol holds as its protocol; null in a constructor that runs before this one's.
    static inline IProtocol const *const the_sentinel = no_protocol();

    /// The session's bytes given to the backend, started (`serves_a_started_backend()`, read by the caller), which copies
    /// them. They leave the output first, and the session is not read after. Nothing is drained, nothing told.
    template <typename Endpoint>
    QB_GNU_ALWAYS_INLINE static void
    give_output(Endpoint &ep, StreamSession &session, stream_key const &key, std::size_t size) {
        auto                            &out = detail::session_part(session).out();
        const std::span<const std::byte> bytes{reinterpret_cast<const std::byte *>(out.begin()), size};
        out.reset();
        detail::session_part(session).account_written(size);
        try {
            ep._backend->send_stream_data(ep.connection_for(key.connection_id), key.stream_id, bytes, false);
        } catch (...) {
            detail::state_of(session)._bytes_written -= size; // refused: not written
            throw;
        }
    }
    /// What the backend refused, by a throw, before anything was told: the session ends as in `drain_stream_output()`.
    template <typename Endpoint, typename Call>
    QB_NOINLINE QB_COLD static void
    refused_here(io_handler &self, Endpoint &ep, StreamSession &session, stream_key const &key, Call &call) {
        const auto keep        = held(self, session);
        const bool server_role = ep.server_role();
        const auto epoch       = epoch_of(ep);
        const auto give        = [&ep, server_role, epoch](std::uint64_t cid, std::uint64_t sid, std::uint64_t bytes) {
            if (epoch_of(ep) == epoch)
                give_back(ep, cid, sid, bytes, server_role);
        };
        end_on_refused_send(session);
        refused_send_ends(self, ep, session, key.connection_id, key.stream_id, give, epoch);
        ep.drain_under(call.frame());
    }
    template <typename Endpoint>
    [[nodiscard]] QB_GNU_ALWAYS_INLINE static bool
    flush_then_tell(io_handler &self, Endpoint &ep, StreamSession &session) {
        const std::size_t size = detail::session_part(session).pendingWrite();
        if (size == 0)
            return true;
        if (!ep.serves_a_started_backend()) [[unlikely]]
            return false; // none to give the output to: it stays the session's (Huly QB-1389)
        const stream_key key{detail::session_part(session).connection_id(), detail::session_part(session).id()};
        auto             call = call_on(ep);
        try {
            give_output(ep, session, key, size);
        } catch (...) {
            refused_here(self, ep, session, key, call);
            throw;
        }
        bool goes_on = true;
        {
            handed_over        hand_over{session};
            const handing_over scope{self, hand_over};
            if (!facades_tell_all(ep)) [[unlikely]]
                keep_handed_over(self);
            ep.drain_under(call.frame());
            if (scope.told()) [[unlikely]]
                goes_on = goes_on_after(self, ep, session, hand_over.owner);
        }
        call.finish();
        return goes_on;
    }
    /// Something was told under the hand-over: what that code had the session publish is handed over too, and whether it goes
    /// on is read from it.
    template <typename Endpoint>
    [[nodiscard]] QB_NOINLINE QB_COLD static bool
    goes_on_after(io_handler &self, Endpoint &ep, StreamSession &session, std::shared_ptr<StreamSession> &owner) {
        const kept_session kept{self, std::move(owner)};
        if (only_gives(session) && detail::session_part(session).pendingWrite() == 0)
            return true;
        return hand_over_what_it_holds(self, ep, session, ep.server_role()) == detail::stream_end::open
               && stream_goes_on(self, session, kept.shared());
    }
    /// The bytes, what the backend reports of them, then the FIN: what code told there writes to the session leaves before
    /// it. The packets are drained once, after the FIN.
    template <typename Endpoint>
    [[nodiscard]] static bool
    finish_then_tell(io_handler &self, Endpoint &ep, StreamSession &session) {
        // None to give the output to, nor the FIN: the session keeps the one, its stream is not finished (Huly QB-1389). Asked
        // once: what replaces the backend is told under the drain below, and `finished_after()` goes on from there.
        if (!ep.serves_a_started_backend()) [[unlikely]]
            return false;
        const std::size_t size = detail::session_part(session).pendingWrite();
        const stream_key  key{detail::session_part(session).connection_id(), detail::session_part(session).id()};
        auto              call = call_on(ep);
        if (size > 0) {
            try {
                give_output(ep, session, key, size);
            } catch (...) {
                refused_here(self, ep, session, key, call);
                throw;
            }
            handed_over        hand_over{session};
            const handing_over scope{self, hand_over};
            if (!facades_tell_all(ep)) [[unlikely]]
                keep_handed_over(self);
            ep.drain_events_under(call.frame());
            if (scope.told()) [[unlikely]]
                return finished_after(self, ep, session, hand_over.owner, call);
        }
        try {
            fin_sent_for(self, session);
            ep._backend->send_stream_data(ep.connection_for(key.connection_id), key.stream_id, {}, true);
            fin_went_for(self, session);
        } catch (...) {
            refused_here(self, ep, session, key, call);
            throw;
        }
        ep.drain_under(call.frame());
        call.finish();
        return true;
    }
    /// Something was told before the FIN: the session is finished as one that code may have written to, ended, taken out or
    /// finished -- a FIN it sent is this finish's too.
    template <typename Endpoint, typename Call>
    [[nodiscard]] QB_NOINLINE QB_COLD static bool
    finished_after(io_handler &self, Endpoint &ep, StreamSession &session, std::shared_ptr<StreamSession> &owner, Call &call) {
        bool sent = false;
        {
            const kept_session kept{self, std::move(owner)};
            sent = finish_kept(self, ep, session, kept.shared(), ep.server_role()) || tracked(session)._fin_sent;
        }
        if (!sent)
            ep.drain_under(call.frame()); // the packets of what was given
        call.finish();
        return sent;
    }

    // A session that outlives the registry: someone else owns it (Huly QB-1284).

    /// The two counts a session's notice points to, made at the first one (`_taken_out_deaths`).
    static void
    make_the_counts(io_handler &self) {
        if (self.qb_registry_._taken_out_deaths)
            return;
        const auto both                     = std::make_shared<std::array<std::atomic<std::size_t>, 2>>();
        self.qb_registry_._taken_out_deaths = {both, both->data()};
    }
    /// The count nobody reads, as a notice points to it. Once the counts are made.
    [[nodiscard]] static std::shared_ptr<std::atomic<std::size_t>>
    uncounted(io_handler const &self) noexcept {
        return {self.qb_registry_._taken_out_deaths, self.qb_registry_._taken_out_deaths.get() + 1};
    }

    /// By stream id alone: connection 0's session, else the only one of that id: every session read.
    [[nodiscard]] static std::shared_ptr<StreamSession>
    owner_of(io_handler const &self, std::uint64_t stream_id) noexcept {
        if (auto exact = owner_of(self, 0, stream_id))
            return exact;
        std::shared_ptr<StreamSession> match;
        for (auto const &entry : self._sessions) {
            if (entry.first.stream_id != stream_id)
                continue;
            if (match)
                return nullptr;
            match = entry.second;
        }
        return match;
    }
    /// The owner of a session of the registry, for a call of the registry's own: nothing is handed out.
    [[nodiscard]] static std::shared_ptr<StreamSession>
    owner_of(io_handler const &self, std::uint64_t connection_id, std::uint64_t stream_id) noexcept {
        const auto at = self._sessions.find({connection_id, stream_id});
        return at == self._sessions.end() ? nullptr : at->second;
    }

    /// The program is given an owner, or the table.
    static void
    hands_out(io_handler const &self) noexcept {
        self.qb_registry_._handed_out = true;
    }
    /// A class whose objects give owners of themselves (`std::enable_shared_from_this`).
    [[nodiscard]] static constexpr bool
    owns_itself() noexcept {
        return qb::detail::has_part<StreamSession, std::enable_shared_from_this>;
    }
    /// Whether someone else may own a session the registry holds no more: the program, or a call of the registry on the
    /// stack, for which the answer changes nothing.
    [[nodiscard]] static bool
    owned_elsewhere(io_handler const &self, std::shared_ptr<StreamSession> const &session) noexcept {
        return (self.qb_registry_._handed_out || owns_itself()) && session.use_count() > 1;
    }

    /// A session let go while someone else owns it keeps a notice of the registry, so that a `dispose()` made after the
    /// server's destruction tells no server (`outlived()`): it read the one destroyed. None for a session disposed of --
    /// its `dispose()` answers at once --, nor for one taken out, whose notice counts its death. With no room for the
    /// counts it is disposed of now, nothing told: what is left to it is that `dispose()`.
    QB_NOINLINE QB_COLD static void
    may_outlive(io_handler &self, StreamSession &session) noexcept {
        if constexpr (qb::detail::has_part<StreamSession, quic::client, detail::session_base>) {
            auto &notice = detail::session_part(session)._taken_out_notice;
            if (disposed(session) || !notice.expired())
                return;
            try {
                make_the_counts(self);
                notice = uncounted(self);
            } catch (...) {
                detail::state_of(session)._is_disposed = true;
            }
        }
    }

    /// A session the registry's end lets go while someone else owns it ends with the registry: disposed of, with nothing
    /// told -- its server is being destroyed. From then on it is not connected, takes no output, dispatches nothing it is
    /// handed, and its `dispose()` does nothing; its inactivity timer (`use<T>::timeout`), if it has one, is stopped. It
    /// was left as it was, with a `server()` that names a destroyed object, which its `dispose()` told of its end.
    QB_NOINLINE QB_COLD static void
    ends_with_the_registry(StreamSession &session) noexcept {
        if constexpr (qb::detail::has_part<StreamSession, quic::client, detail::session_base>) {
            detail::state_of(session)._is_disposed = true;
            if constexpr (requires { requires !std::is_void_v<qb::detail::found_part<StreamSession, with_timeout>>; })
                static_cast<qb::detail::found_part<StreamSession, with_timeout> &>(session).setTimeout({});
        }
    }

    /// The registry's end, before its table lets them go: the sessions someone else owns (`ends_with_the_registry()`).
    QB_NOINLINE QB_COLD static void
    end_those_owned_elsewhere(io_handler &self) noexcept {
        for (auto const &[key, session] : self._sessions)
            if (session.use_count() > 1)
                ends_with_the_registry(*session);
    }

    /// Whether the registry that let this session go was destroyed since: its notice points to nothing any more.
    template <typename Session>
    [[nodiscard]] static bool
    outlived(detail::session_base<Session> const &session) noexcept {
        const std::weak_ptr<std::atomic<std::size_t>> none;
        auto const                                   &notice = session._taken_out_notice;
        return notice.expired() && (none.owner_before(notice) || notice.owner_before(none));
    }
};

/**
 * @brief An endpoint and the registry of its stream sessions through one base, as qb's two facades are built: the
 *        registry ends in this class's destructor, before either of them is destroyed.
 * @details The sessions the registry still holds are let go there (`io_handler::end_()`), and their destructors are the
 *          program's code: they may reset or finish a stream, send, credit, close the endpoint, unregister a sibling --
 *          calls of the endpoint, which drain its events. While this destructor runs the object is of this class: what
 *          the endpoint tells -- an event of any kind, a drain's hooks, a replaced backend -- reaches the endpoint's own
 *          handlers, which do nothing, and no override of a class derived from this one. A facade overrides those
 *          handlers to call the program's class, whose destructor has run by then and whose members are destroyed: it
 *          derives from this class, never from the endpoint and the registry side by side -- the registry's own
 *          destructor runs while the endpoint is still the facade's, overrides included. The endpoint goes on to its
 *          own end after the registry's: it closes as it is destroyed, its handlers its own.
 */
template <typename Endpoint, typename Derived, typename StreamSession>
class endpoint_with_sessions
    : public Endpoint
    , public io_handler<Derived, StreamSession> {
    using handler_type = io_handler<Derived, StreamSession>;

public:
    using Endpoint::Endpoint;
    ~endpoint_with_sessions() {
        handler_type::qb_registry_::end_(*this); // the sessions let go while the object is of this class: nothing of theirs is told above it
    }

    // What a stream session may call on its server or connector is declared here and in this class's bases -- the
    // endpoint, the registry --, not in the facade above. At the registry's end a session's destructor, and what it
    // runs (its `on(event::disconnected)` under a `dispose()`), call members of an object that still lives. The
    // destructor of the program's class has run by then and its data members are destroyed: a member that class
    // declares, and one the facade template declares for the program to call (`listen()`, `connect()`), are not for a
    // session to call from there. A program whose sessions need their server's own members as they end lets them go
    // while it lives: `clearSessions()` in its destructor.

    /// By stream id alone: every session of the registry read when no connection 0 holds it -- on a server, name the connection.
    [[nodiscard]] StreamSession *
    stream_session(std::uint64_t stream_id) noexcept {
        return handler_type::session(stream_id);
    }

    [[nodiscard]] StreamSession *
    stream_session(std::uint64_t connection_id, std::uint64_t stream_id) noexcept {
        return handler_type::session(connection_id, stream_id);
    }

    /// Opens a stream and registers its session. @return nullptr when the session is refused -- the cap, its creation
    /// hook removed it or threw, the registry ends --: the stream it opened is reset (code 1), never left open (`io_handler`).
    [[nodiscard]] StreamSession *
    open_bidirectional_stream_session(std::uint64_t connection_id = 0) {
        const auto stream = this->open_bidirectional_stream(connection_id);
        return handler_type::__open_stream_session__(static_cast<Endpoint &>(*this), stream.connection_id(), stream.id());
    }

    /// As `open_bidirectional_stream_session()`, for a unidirectional stream.
    [[nodiscard]] StreamSession *
    open_unidirectional_stream_session(std::uint64_t connection_id = 0) {
        const auto stream = this->open_unidirectional_stream(connection_id);
        return handler_type::__open_stream_session__(static_cast<Endpoint &>(*this), stream.connection_id(), stream.id());
    }
    /// By stream id alone: every session of the registry read when no connection 0 holds it -- on a server, name the connection.
    bool
    flush_stream_session(std::uint64_t stream_id) {
        if constexpr (handler_type::qb_registry_::template tells_last<Endpoint>()) {
            auto *const session = handler_type::session(stream_id); // no owner: nothing of the program runs before its last read
            return session && handler_type::__flush_session__(static_cast<Endpoint &>(*this), *session, this->server_role());
        } else {
            const auto session = handler_type::qb_registry_::owner_of(*this, stream_id);
            return session && handler_type::qb_registry_::flush_found(*this, static_cast<Endpoint &>(*this), session, this->server_role());
        }
    }

    bool
    flush_stream_session(std::uint64_t connection_id, std::uint64_t stream_id) {
        if constexpr (handler_type::qb_registry_::template tells_last<Endpoint>()) {
            auto *const session = handler_type::session(connection_id, stream_id); // no owner: nothing of the program runs before its last read
            return session && handler_type::__flush_session__(static_cast<Endpoint &>(*this), *session, this->server_role());
        } else {
            const auto session = handler_type::qb_registry_::owner_of(*this, connection_id, stream_id);
            return session && handler_type::qb_registry_::flush_found(*this, static_cast<Endpoint &>(*this), session, this->server_role());
        }
    }

    /// Hands the session's output over. @return Whether the session goes on: false when it had ended -- its stream
    /// reset --, its protocol ended it -- its output delivered, its stream finished --, it had been disposed of
    /// already, or its stream is gone -- closed whole, a close its own send delivered included, or its connection's
    /// sessions cleared: nothing is reset or finished on it then; a close of one half leaves our sending half to it. A
    /// session taken out of the registry goes on while its stream does (Huly QB-1283). False also with an output, or the
    /// FIN its protocol owes, that no started backend is there to take: the session keeps it, for a flush once one is
    /// started (Huly QB-1389).
    bool
    flush_stream_session(StreamSession &session) {
        return handler_type::__flush_session__(static_cast<Endpoint &>(*this), session, this->server_role());
    }
    /// By stream id alone: every session of the registry read when no connection 0 holds it -- on a server, name the connection.
    bool
    finish_stream_session(std::uint64_t stream_id) {
        if constexpr (handler_type::qb_registry_::template tells_last<Endpoint>()) {
            auto *const session = handler_type::session(stream_id); // no owner: nothing of the program runs before its last read
            return session && handler_type::__finish_session__(static_cast<Endpoint &>(*this), *session, this->server_role());
        } else {
            const auto session = handler_type::qb_registry_::owner_of(*this, stream_id);
            return session && handler_type::qb_registry_::finish_found(*this, static_cast<Endpoint &>(*this), session, this->server_role());
        }
    }

    bool
    finish_stream_session(std::uint64_t connection_id, std::uint64_t stream_id) {
        if constexpr (handler_type::qb_registry_::template tells_last<Endpoint>()) {
            auto *const session = handler_type::session(connection_id, stream_id); // no owner: nothing of the program runs before its last read
            return session && handler_type::__finish_session__(static_cast<Endpoint &>(*this), *session, this->server_role());
        } else {
            const auto session = handler_type::qb_registry_::owner_of(*this, connection_id, stream_id);
            return session && handler_type::qb_registry_::finish_found(*this, static_cast<Endpoint &>(*this), session, this->server_role());
        }
    }

    /// Hands the session's output over, then finishes its stream (FIN). @return Whether a FIN was sent for it in this
    /// call: false when the session had ended -- its stream reset -- or been disposed of already, when its stream is
    /// gone, when it was finished already, for a stream with no half of ours, and with no started backend.
    /// One FIN, whoever sends it -- one the
    /// backend refuses ends the session, its stream reset --, and nothing written after it leaves (Huly
    /// QB-1283).
    bool
    finish_stream_session(StreamSession &session) {
        return handler_type::__finish_session__(static_cast<Endpoint &>(*this), session, this->server_role());
    }
};

/// The endpoint that carries a registry, for the registry's own frames and calls: reached through
/// `endpoint_with_sessions` where the class the registry serves derives from it -- the class the object is of while the
/// registry ends, the program's class being destroyed by then --, else through that class itself. Declared after the
/// registry, which calls it unqualified: found by the registry's own type, where each of its functions is used.
template <typename Derived, typename StreamSession>
[[nodiscard]] detail::endpoint_of<Derived> &
endpoint_carrying(io_handler<Derived, StreamSession> &registry) noexcept {
    using carrier = endpoint_with_sessions<detail::endpoint_of<Derived>, Derived, StreamSession>;
    if constexpr (std::is_base_of_v<carrier, Derived>)
        return static_cast<carrier &>(registry);
    else
        return static_cast<Derived &>(registry);
}

/// A door into a QUIC registry for qb's own tests, declared here and defined by them alone; the product has no
/// definition of it.
template <typename Handler>
struct io_handler_test_peer;

} // namespace qb::io::async::quic

#endif // QB_IO_ASYNC_QUIC_IO_HANDLER_H_
