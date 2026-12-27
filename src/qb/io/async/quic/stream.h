/**
 * @file qb/io/async/quic/stream.h
 * @brief QUIC stream facade for qb async sessions.
 */

#ifndef QB_IO_ASYNC_QUIC_STREAM_H_
#define QB_IO_ASYNC_QUIC_STREAM_H_

#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <qb/system/allocator/pipe.h>
#include <qb/utility/type_traits.h>
#include "../buffered_io.h"
#include "../event/io.h"
#include "../protocol.h"
#include "../../quic/types.h"
#include "../../stream.h"

namespace qb::io::async::quic {

class stream {
    std::uint64_t                  _connection_id = 0;
    std::uint64_t                  _id            = 0;
    qb::io::quic::stream_direction _direction     = qb::io::quic::stream_direction::bidirectional;
    qb::io::quic::stream_origin    _origin        = qb::io::quic::stream_origin::local;
    bool                           _open          = false;

public:
    stream() = default;

    stream(std::uint64_t id, qb::io::quic::stream_direction direction, qb::io::quic::stream_origin origin) noexcept
        : stream(0, id, direction, origin) {}

    stream(std::uint64_t connection_id, std::uint64_t id, qb::io::quic::stream_direction direction, qb::io::quic::stream_origin origin) noexcept
        : _connection_id(connection_id)
        , _id(id)
        , _direction(direction)
        , _origin(origin)
        , _open(true) {}

    [[nodiscard]] std::uint64_t
    connection_id() const noexcept {
        return _connection_id;
    }
    [[nodiscard]] std::uint64_t
    id() const noexcept {
        return _id;
    }
    [[nodiscard]] bool
    is_open() const noexcept {
        return _open;
    }
    [[nodiscard]] qb::io::quic::stream_direction
    direction() const noexcept {
        return _direction;
    }
    [[nodiscard]] qb::io::quic::stream_origin
    origin() const noexcept {
        return _origin;
    }

    void
    reset(std::uint64_t /*application_error_code*/ = 0) {
        close();
    }

    void
    close() noexcept {
        _open = false;
    }
};

template <typename Derived, typename Server = void>
class client;

namespace detail {

template <typename Derived>
class session_base : public qb::io::async::buffered_io<Derived> {
    friend std::type_identity<session_base>
    qb_part_found(qb::detail::part_tag<session_base>, const volatile void *) {
        return {};
    }
    using base_t = qb::io::async::buffered_io<Derived>;
    qb::allocator::pipe<char> _in;
    qb::allocator::pipe<char> _out;
    std::uint64_t             _connection_id         = 0;
    std::uint64_t             _stream_id             = 0;
    std::size_t               _max_read_buffer_size  = QB_MAX_READ_BUFFER_SIZE;
    std::size_t               _max_write_buffer_size = QB_MAX_WRITE_BUFFER_SIZE;
    bool                      _open                  = false;
    // What only the registry knows of its stream, written by the facade's io_handler (Huly QB-1283): a
    // session the application holds past its registry's entry is told by none of its own handlers.
    bool _stream_gone = false; ///< Its stream closed, or its connection's sessions were cleared: nothing to reset or finish
    bool _fin_sent    = false; ///< Its stream's FIN went out: one FIN, whoever sends it, and nothing written after it
    bool _fin_went    = false; ///< Its FIN's send returned: it left (a refused one did not) -- the stream is finished, never reset
    // While the registry keeps it taken out (`io_handler::_taken_out`): its destruction is counted there, and the
    // registry settles the stream it leaves after its endpoint's next drain.
    std::weak_ptr<std::atomic<std::size_t>> _taken_out_notice;

    template <typename, typename>
    friend class qb::io::async::quic::io_handler;

public:
    using base_io_t = base_t;

    /// The io base's `publish(args...)`, refused as `publish(char const *, std::size_t)` refuses: once the session was
    /// closed, its stream's FIN went out or its stream is gone (Huly QB-1283) -- nothing of it would
    /// leave (the hand-over drops it), and it is not taken. Returns the output, as the base does.
    template <typename... Args>
    auto &
    publish(Args &&...args) {
        if (!_open || _fin_sent || _stream_gone) [[unlikely]]
            return this->out();
        return base_t::publish(std::forward<Args>(args)...);
    }

    /// `*this << data`: this session's `publish()` -- the base's writes past the refusal.
    template <typename T>
    Derived &
    operator<<(T &&data) {
        publish(std::forward<T>(data));
        return static_cast<Derived &>(*this);
    }

    session_base() {
        attach_protocol_if_declared();
    }

    explicit session_base(std::uint64_t stream_id)
        : _stream_id(stream_id)
        , _open(true) {
        attach_protocol_if_declared();
    }

    session_base(std::uint64_t connection_id, std::uint64_t stream_id)
        : _connection_id(connection_id)
        , _stream_id(stream_id)
        , _open(true) {
        attach_protocol_if_declared();
    }

    session_base(session_base const &)            = delete;
    session_base &operator=(session_base const &) = delete;
    session_base(session_base &&)                 = delete;
    session_base &operator=(session_base &&)      = delete;
    /// Tells the registry that kept it taken out that it is gone (no allocation: a count it reads after its next
    /// drain).
    ~session_base() noexcept {
        if (const auto notice = _taken_out_notice.lock())
            ++*notice;
    }

    [[nodiscard]] std::uint64_t
    id() const noexcept {
        return _stream_id;
    }
    [[nodiscard]] std::uint64_t
    connection_id() const noexcept {
        return _connection_id;
    }
    [[nodiscard]] bool
    is_open() const noexcept {
        return _open;
    }
    [[nodiscard]] qb::allocator::pipe<char> &
    in() noexcept {
        return _in;
    }
    [[nodiscard]] qb::allocator::pipe<char> &
    out() noexcept {
        return _out;
    }
    [[nodiscard]] std::size_t
    pendingRead() const noexcept {
        return _in.size();
    }
    [[nodiscard]] std::size_t
    pendingWrite() const noexcept {
        return _out.size();
    }
    [[nodiscard]] std::size_t
    max_read_buffer_size() const noexcept {
        return _max_read_buffer_size;
    }
    [[nodiscard]] std::size_t
    max_write_buffer_size() const noexcept {
        return _max_write_buffer_size;
    }

    void
    set_max_read_buffer_size(std::size_t value) noexcept {
        _max_read_buffer_size = value;
    }

    void
    set_max_write_buffer_size(std::size_t value) noexcept {
        _max_write_buffer_size = value;
    }

    void
    assign_stream_id(std::uint64_t stream_id) noexcept {
        _stream_id   = stream_id;
        _open        = true;
        _stream_gone = false;
        _fin_sent    = false;
        _fin_went    = false;
    }

    void
    assign_connection_id(std::uint64_t connection_id) noexcept {
        _connection_id = connection_id;
    }

    void
    assign_quic_ids(std::uint64_t connection_id, std::uint64_t stream_id) noexcept {
        _connection_id = connection_id;
        _stream_id     = stream_id;
        _open          = true;
        _stream_gone   = false;
        _fin_sent      = false;
        _fin_went      = false;
    }

    bool
    append(std::string_view data) {
        if (data.empty())
            return true;
        const auto max_read = max_read_buffer_size();
        if (max_read != static_cast<std::size_t>(-1) && pendingRead() + data.size() > max_read) {
            this->disconnect(qb::io::async::event::disconnect_reason::buffer_overflow);
            return false;
        }
        char *place = nullptr;
        if (!_in.take_back(data.size(), place)) [[unlikely]] {
            // The memory refused: these octets are lost, and the stream with them. The session's caller ends it, with
            // what a stream transport's read answers there: no reason, the error ENOMEM (Huly QB-1397).
            static_cast<void>(qb::detail::refused_growth());
            this->_system_error = qb::io::socket_error_no_memory;
            return false;
        }
        std::memcpy(place, data.data(), data.size());
        this->account_read(data.size());
        return true;
    }

    bool
    append(std::span<const std::byte> data) {
        return append(std::string_view{reinterpret_cast<const char *>(data.data()), data.size()});
    }

    char *
    publish(char const *data, std::size_t size) {
        // Nothing more once the session has ended or been disposed of, as buffered_io::publish() refuses it,
        // nor once its stream's FIN went out or its stream is gone: nothing of it leaves after its
        // end.
        if (!_open || _fin_sent || _stream_gone || !this->is_connected()) [[unlikely]]
            return nullptr;
        const auto max_write = max_write_buffer_size();
        if (max_write < pendingWrite() || size > max_write - pendingWrite()) {
            this->disconnect(qb::io::async::event::disconnect_reason::buffer_overflow);
            return nullptr;
        }
        char *place = nullptr;
        if (!_out.take_back_from(size, data, place)) [[unlikely]] {
            static_cast<void>(qb::detail::refused_growth());
            return nullptr;
        }
        return static_cast<char *>(std::memcpy(place, data, size));
    }

    bool
    process() noexcept {
        base_t::template qb_is_fed<Derived>();
        base_t::template qb_names_its_stream<Derived>();
        return base_t::process_input();
    }

    void
    flush(std::size_t size) noexcept {
        qb::detail::consume_front(_in, size); // a handler that closed the stream emptied it
    }

    /// Closes this side alone: what the two buffers hold is dropped, and nothing more is published. The peer is told nothing
    /// and its data still comes to the session's handlers: `disconnect()` is what ends the session.
    void
    close() noexcept {
        _open = false;
        _in.reset();
        _out.reset();
    }

private:
    QB_NO_SANITIZE_VPTR void // the constructors' own: `Derived` is under construction, its protocol only keeps the reference
    attach_protocol_if_declared() {
        if constexpr (qb::has_type_Protocol<Derived>) {
            if constexpr (!std::is_void_v<typename Derived::Protocol>) {
                this->template switch_protocol<typename Derived::Protocol>(static_cast<Derived &>(*this));
            }
        }
    }
};

/// The stop of an endpoint destroyed under one of its own frames, made by that frame when control returns to it (Huly
/// QB-1284): one line on stderr that names the rule and what to write instead -- the frame's place says which, a
/// destruction under a handler or a frame held across a suspension --, the same line logged at the critical level
/// where logging is built, then `std::terminate()`, in every build. Defined with the loop's other named stops
/// (async/listener.cpp).
[[noreturn]] void refuse_endpoint_destroyed_under_its_frames(void const *frame) noexcept;

/**
 * @brief A frame's node in the chain of its endpoint's live frames (Huly QB-1284): a call the program or a layer opens
 *        (`endpoint::call_scope`), a frame it takes around the program's code (`endpoint::handler_frame`). The
 *        endpoint's own functions hold no node: `endpoint_own_frame`.
 * @details Linked at the frame's start, on the stack: nothing allocated, nothing sized. A frame is an automatic object of
 *          a function that does not suspend under it: kept in a coroutine's frame across a `co_await`, it is off the
 *          stack, and an endpoint destroyed meanwhile -- from outside every handler and call too -- stops the process when
 *          the frame ends, with the line that says so (a suspension's, not a handler's: the refusal reads the frame's
 *          place). The endpoint's destructor marks
 *          every node of its chain; a frame at its end reads its OWN mark first -- set, the endpoint was destroyed under
 *          it, and the stop is made there, before anything of the endpoint is read --, else unlinks itself. A frame that
 *          never ends refuses nothing: `std::exit()` from a handler destroys a static endpoint, a heap one a static owns,
 *          a thread_local one, under frames that never resume, and the process exits as it was asked to. The frames of
 *          one endpoint are its thread's; they end in any order (a coroutine may keep one past those that began after it).
 */
class endpoint_frame {
public:
    explicit endpoint_frame(endpoint_frame *&chain) noexcept
        : _chain(&chain)
        , _next(chain) {
        if (_next)
            _next->_prev = this;
        // The address of a frame on the stack, stored in its endpoint: g++ 12 and later (-Wdangling-pointer, in -Wall)
        // cannot see that it leaves when the frame ends -- leave() unlinks it, or stops the process there, and a frame
        // that never ends never returns to read it. A false positive, silenced at this one store, in every unit that
        // compiles the header: a consumer's -Werror included.
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#endif
        chain = this;
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic pop
#endif
    }
    endpoint_frame(endpoint_frame const &)            = delete;
    endpoint_frame &operator=(endpoint_frame const &) = delete;
    endpoint_frame(endpoint_frame &&)                 = delete;
    endpoint_frame &operator=(endpoint_frame &&)      = delete;
    ~endpoint_frame()                                 = default;

    /// The frame's end: the stop when its endpoint was destroyed under it -- its own mark read, the endpoint never --,
    /// else out of the chain.
    void
    leave() noexcept {
        if (_ended) [[unlikely]]
            refuse_endpoint_destroyed_under_its_frames(this); // its place says whose: a handler's, or a suspension's
        if (_prev)
            _prev->_next = _next;
        else
            *_chain = _next;
        if (_next)
            _next->_prev = _prev;
    }

    /// The endpoint's destructor, last: every frame it is destroyed under is marked.
    static void
    end_every(endpoint_frame *chain) noexcept {
        for (; chain; chain = chain->_next)
            chain->_ended = true;
    }

private:
    endpoint_frame **_chain;
    endpoint_frame  *_prev = nullptr;
    endpoint_frame  *_next;
    bool             _ended = false;
};

/// The endpoint's pointer to the mark of its outermost own frame set to `ended`, a local of that frame's function.
inline void
name_own_mark(bool *&outermost, bool &ended) noexcept {
    // The address of a mark on the stack, stored in its endpoint, as a node's is (`endpoint_frame`): g++'s
    // -Wdangling-pointer cannot see that leave() takes it back.
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#endif
    outermost = &ended;
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic pop
#endif
}

/**
 * @brief A frame one of the endpoint's own functions holds while the program's code may run under it, and the one mark
 *        the frames of a stack share (Huly QB-1284).
 * @details An automatic object of a function of the endpoint, none of which suspends: such frames nest on one stack, so
 *          the outermost one's mark stands for every frame under it. A frame that finds the endpoint's pointer null is
 *          the outermost: it sets the pointer to its own mark, and clears it at its end; a frame that finds it set keeps
 *          what it points to. Nothing is linked: a send made outside every frame sets one pointer and clears it, one made
 *          under a handler sets nothing. The endpoint's destructor sets that mark, with every node of its chain. A frame
 *          reads the mark first at its end, and at each return of the program's code under it (`returned()`): set, the
 *          endpoint was destroyed under it, and the stop is made there, before anything of the endpoint is read. A frame
 *          the program builds -- `endpoint::call_scope`, `endpoint::handler_frame` -- is never one of these: a coroutine
 *          may keep it across a suspension, past every frame of the stack it began under, so it keeps a node of its own
 *          (`endpoint_frame`), and stands for no other frame.
 */
class endpoint_own_frame {
public:
    /// `outermost`: the endpoint's pointer to the mark of its outermost own frame on this stack -- null with none.
    explicit endpoint_own_frame(bool *&outermost) noexcept
        : _mark(outermost) {
        if (_mark)
            return; // under a frame of the endpoint's own: that frame's mark is this one's
        _mark = &_ended;
        _set  = &outermost;
        name_own_mark(outermost, _ended);
    }
    endpoint_own_frame(endpoint_own_frame const &)            = delete;
    endpoint_own_frame &operator=(endpoint_own_frame const &) = delete;
    endpoint_own_frame(endpoint_own_frame &&)                 = delete;
    endpoint_own_frame &operator=(endpoint_own_frame &&)      = delete;
    ~endpoint_own_frame()                                     = default;

    /// The program's code returned under the frame, or threw: the stop when the endpoint was destroyed under it -- the
    /// mark read, the endpoint never.
    void
    returned() const noexcept {
        if (*_mark) [[unlikely]]
            refuse_endpoint_destroyed_under_its_frames(this); // on the stack: a handler's line
    }

    /// The frame's end: the mark read first, then the endpoint's pointer cleared when this frame set it.
    void
    leave() noexcept {
        returned();
        if (_set)
            *_set = nullptr;
    }

    /// The end of a call's frame under another call of the endpoint (`endpoint::own_call`): it reads nothing -- every
    /// return of the program's code under it was read where it returned, and the outer call reads the mark at its end --
    /// unless it is the outermost frame of its stack, under a `call_scope` the program opened, which it then ends.
    void
    leave_under_a_call() noexcept {
        if (_set)
            leave();
    }

private:
    friend class endpoint_own_mark;
    bool  *_mark;            ///< the outermost frame's mark: its own when it is the outermost
    bool **_set   = nullptr; ///< the endpoint's pointer, when this frame set it
    bool   _ended = false;   ///< set by the endpoint's destructor, through its pointer
};

/// The mark an own frame reads, handed by value to the functions that run under the frame (Huly QB-1284): each return
/// of the program's code reads the mark itself, one load and one branch, where the frame handed by reference had its
/// pointer to the mark loaded first at each.
class endpoint_own_mark {
public:
    endpoint_own_mark(endpoint_own_frame const &frame) noexcept // implicit: a frame is handed as its mark
        : _mark(frame._mark) {}
    explicit endpoint_own_mark(bool const *mark) noexcept
        : _mark(mark) {}

    /// The program's code returned, or threw: the stop when the endpoint was destroyed under it -- the mark read, the
    /// endpoint never.
    void
    returned() const noexcept {
        if (*_mark) [[unlikely]]
            refuse_endpoint_destroyed_under_its_frames(_mark); // on the stack: a handler's line
    }

private:
    bool const *_mark;
};

} // namespace detail

template <typename Derived, typename Server>
class client : public detail::session_base<Derived> {
    friend std::type_identity<client>
    qb_part_found(qb::detail::part_tag<client>, const volatile void *) {
        return {};
    }
    using base_t    = detail::session_base<Derived>;
    Server *_server = nullptr;

public:
    using base_io_t                        = base_t;
    using IOServer                         = Server;
    constexpr static const bool has_server = true;

    client() = delete;

    explicit client(Server &server)
        : _server(std::addressof(server)) {}

    client(Server &server, std::uint64_t stream_id)
        : base_t(stream_id)
        , _server(std::addressof(server)) {}

    client(client const &)            = delete;
    client &operator=(client const &) = delete;
    client(client &&)                 = delete;
    client &operator=(client &&)      = delete;
    ~client() noexcept                = default;

    [[nodiscard]] Server &
    server() noexcept {
        return *_server;
    }
    [[nodiscard]] Server const &
    server() const noexcept {
        return *_server;
    }
};

template <typename Derived>
class client<Derived, void> : public detail::session_base<Derived> {
    friend std::type_identity<client>
    qb_part_found(qb::detail::part_tag<client>, const volatile void *) {
        return {};
    }
    using base_t = detail::session_base<Derived>;

public:
    using base_io_t = base_t;
    using base_t::base_t;
    constexpr static const bool has_server = false;

    client()                          = default;
    client(client const &)            = delete;
    client &operator=(client const &) = delete;
    client(client &&)                 = delete;
    client &operator=(client &&)      = delete;
    ~client() noexcept                = default;
};

template <typename Derived>
using stream_session = client<Derived, void>;

} // namespace qb::io::async::quic

#endif // QB_IO_ASYNC_QUIC_STREAM_H_
