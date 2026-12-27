/**
 * @file qb/io/stream.h
 * @brief Core stream abstraction classes for the QB IO library
 *
 * This file provides the fundamental stream abstraction classes that serve
 * as the foundation for all transport implementations in the QB IO library.
 * It defines three template classes:
 * - istream: Input stream functionality
 * - ostream: Output stream functionality
 * - stream: Combined input/output stream functionality
 *
 * These templates are parameterized by an IO type that implements the actual
 * transport-specific operations.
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
 * @ingroup IO
 */

#ifndef QB_IO_STREAM_H_
#define QB_IO_STREAM_H_
#include <concepts>
#include <cstddef>
#include <qb/io/config.h>
#include <qb/io/system/sys__socket.h>
#include <qb/system/allocator/pipe.h>
#include <qb/utility/part.h>
#include <qb/utility/type_traits.h>

namespace qb::io::tcp {
class socket;
namespace ssl {
class socket;
}
} // namespace qb::io::tcp
namespace qb::io::udp {
class socket;
}

namespace qb::detail {

/// Whether a transport's `close()` and `disconnect()` are the members these types name.
template <typename Transport, typename Close, typename Disconnect>
concept ends_by = requires {
    { &Transport::close } -> std::same_as<Close>;
    { &Transport::disconnect } -> std::same_as<Disconnect>;
};

/// Whether a transport ends as qb's own sockets do: its `disconnect()` is theirs, a `shutdown()` of both directions, and
/// its `close()` theirs too, which makes that shutdown again before it lets the descriptor go. The members' own types
/// say it: a transport of the application's that derives from a socket and replaces either is not one. The TLS socket has
/// a `disconnect()` of its own and the `close()` of the TCP one. That each of the three sockets is one is asserted where
/// its transport is defined (`transport/tcp.h`, `stcp.h`, `udp.h`): here they are declared alone.
template <typename Transport>
concept ends_as_a_socket = ends_by<Transport, void (qb::io::tcp::socket::*)(int), int (qb::io::tcp::socket::*)() const noexcept>
                           || ends_by<Transport, void (qb::io::tcp::socket::*)(int), int (qb::io::tcp::ssl::socket::*)() noexcept>
                           || ends_by<Transport, void (qb::io::udp::socket::*)(int), int (qb::io::udp::socket::*)() const noexcept>;

/// Disconnects @p transport, where it can be, and closes it: the end of a stream, and of a connection its peer ended.
/// A socket is asked for one shutdown, which disconnect() makes: both directions, on every system whatever the peer did
/// first, and so for every holder of a duplicated descriptor (Huly QB-1270). Asked again by the close() that follows, it
/// told nobody anything more, and was a call above 3.3.0's two on macOS, where the first may take two (QB-1284).
template <typename Transport>
void
end_and_close(Transport &transport) noexcept {
    if constexpr (qb::has_disconnect<Transport>)
        static_cast<void>(transport.disconnect());
    if constexpr (ends_as_a_socket<Transport>)
        transport.close(QB_SD_NONE);
    else
        transport.close();
}

/// What a transport answers when the system refuses the memory its buffer needs: -1, the last error ENOMEM
/// (`socket_error_no_memory`: WSAENOBUFS on Windows, whose `errno` is ENOMEM too). Here, not in a `detail` of `qb::io`'s
/// own: that name would be ambiguous with a program's `detail` beside `using namespace qb::io;`.
QB_COLD int refused_growth() noexcept;

/// Takes the message of `size` octets a handler has returned from off the front of `input`. An input that holds fewer --
/// the handler emptied it, by a `close()` of its transport -- is left empty: its end never lies before its beginning
/// (Huly QB-1381). Nothing is done for a `size` of 0.
template <typename Input>
QB_GNU_ALWAYS_INLINE void
consume_front(Input &input, std::size_t const size) noexcept {
    input.free_front(size);
    if (static_cast<std::ptrdiff_t>(input.size()) < 0) [[unlikely]]
        input.reset();
}
} // namespace qb::detail

namespace qb::io {

static constexpr int ErrBufferLimitExceeded = -2;

/**
 * @brief A datagram transport's read or write took ONE datagram and delivered or sent nothing -- never a failure of the
 *        socket, which goes on (Huly QB-1284).
 * @details `transport::udp::read()` returns it for a datagram it took off the socket and dropped: longer than the largest
 *          UDP payload (`udp::socket::MaxReceivedDatagramSize`) or than the room under `max_read_buffer_size()` (the
 *          system error is then `EMSGSIZE`), one there is no memory to keep (`ENOMEM`; `WSAENOBUFS` on Windows), or refused
 *          by the system for itself -- on Windows, `WSAEMSGSIZE` and the ICMP reports `WSAECONNRESET` / `WSAENETRESET` of an
 *          earlier send; on POSIX, a connected socket's reports of an earlier send (`ECONNREFUSED` and its kin) --, or sent
 *          from an address no endpoint holds (`ENAMETOOLONG`: an AF_UNIX path past `sun_path`, which XNU binds).
 *          `transport::udp::write()` returns it for the
 *          datagram at the head of its queue that the system refused for itself -- its size, its destination, the
 *          network it goes through; on POSIX, an AF_UNIX destination whose queue is full, at that refusal (on Linux
 *          once a second send, made at once, is refused the same: never the socket's own buffer nor the peer it is
 *          connected to, both waited for) --, which it has retired. Read or write again: the async components do, at
 *          the next readiness, and never end the object for it.
 */
static constexpr int ErrDatagramDropped = -3;

/**
 * @class istream
 * @brief Input stream template class
 *
 * This template class provides input stream functionality for various
 * transport implementations. It manages an input buffer and provides
 * methods for reading data from the underlying IO object into the buffer.
 *
 * @tparam _IO_ The IO type that implements the actual transport operations
 */
template <typename _IO_>
class istream {
    friend std::type_identity<istream>
    qb_part_found(qb::detail::part_tag<istream>, const volatile void *) {
        return {};
    }

public:
    /** @brief Type of the underlying transport IO */
    using transport_io_type = _IO_;

    /** @brief Type of the input buffer */
    using input_buffer_type = qb::allocator::pipe<char>;

protected:
    _IO_              _in;        /**< The underlying IO object */
    input_buffer_type _in_buffer; /**< Buffer for incoming data */
    std::size_t       _max_read_buffer_size =
        QB_MAX_READ_BUFFER_SIZE; /**< Maximum allowed size for the input buffer (DoS protection). Configurable at runtime. */

public:
    /**
     * @brief Destructor
     *
     * Ensures that the stream is closed properly when destroyed.
     */
    ~istream() noexcept {
        close();
    }

    /**
     * @brief Get the underlying transport object
     * @return Reference to the transport object
     */
    [[nodiscard]] _IO_ &
    transport() noexcept {
        return _in;
    }

    /**
     * @brief Get the underlying transport object (const version)
     * @return Const reference to the transport object
     */
    [[nodiscard]] const _IO_ &
    transport() const noexcept {
        return _in;
    }

    /**
     * @brief Get the input buffer
     * @return Reference to the input buffer
     */
    [[nodiscard]] input_buffer_type &
    in() noexcept {
        return _in_buffer;
    }

    /**
     * @brief Get the number of bytes available for reading
     * @return Number of bytes in the input buffer
     */
    [[nodiscard]] std::size_t
    pendingRead() const noexcept {
        return _in_buffer.size();
    }

    /**
     * @brief Get the maximum allowed size for the input buffer
     * @return Maximum buffer size in bytes, or SIZE_MAX (-1) if unlimited
     */
    [[nodiscard]] std::size_t
    max_read_buffer_size() const noexcept {
        return _max_read_buffer_size;
    }

    /**
     * @brief Set the maximum allowed size for the input buffer
     * @param size Maximum buffer size in bytes, or -1 (SIZE_MAX) for unlimited
     * @note The default is `QB_MAX_READ_BUFFER_SIZE` (200 MiB). Setting -1
     *       (SIZE_MAX) disables the limit entirely — not recommended for
     *       network-facing components. This is a security-critical setting that prevents DoS attacks via buffer exhaustion: `read()`
     *       fills the buffer up to it, never past it, and is refused with no room left; 0 refuses every read and ends a lingering close.
     */
    void
    set_max_read_buffer_size(std::size_t size) noexcept {
        _max_read_buffer_size = size;
    }

    /**
     * @brief Read data from the transport into the input buffer
     * @return Number of bytes read on success, error code on failure
     *
     * This method is enabled only if the IO type has a compatible read method.
     * It reads at most `QB_DEFAULT_READ_BUFFER_SIZE` octets, and at most the room left under
     * `max_read_buffer_size()`, then keeps the number of bytes actually read.
     *
     * @note **Security:** The buffer never grows past `max_read_buffer_size()`: a read takes at most the room left, and
     *       once none is left the operation fails with error code -2 (`ErrBufferLimitExceeded`) to prevent DoS attacks.
     */
    /**
     * @brief Read data from the input stream into the internal buffer
     * @return Number of bytes read, or negative value on error (-2, `ErrBufferLimitExceeded`: no room left under the cap; -1,
     *         the last error ENOMEM, WSAENOBUFS on Windows: the system refused the memory, nothing was read; Huly QB-1284)
     *
     * C++20: using requires clause instead of std::enable_if_t for cleaner syntax.
     * This method is only available when the underlying IO type has a compatible read method.
     */
    [[nodiscard]] int
    read() noexcept
    requires qb::has_read_r<_IO_, int, char *, std::size_t>
    {
        // Use safe buffer size that won't overflow when cast to 32-bit for socket APIs
        constexpr std::size_t bucket_read = QB_DEFAULT_READ_BUFFER_SIZE;
        static_assert(bucket_read <= QB_MAX_IO_SIZE, "Buffer size exceeds safe I/O limits");

        if (_in_buffer.size() >= _max_read_buffer_size) {
            return ErrBufferLimitExceeded; // no room left under the cap (or the cap was set under what is buffered)
        }
        // At most the room left under the cap: a cap below the bucket still reads, and no read goes past the cap (Huly QB-86)
        const std::size_t room      = _max_read_buffer_size - _in_buffer.size();
        const std::size_t read_size = room < bucket_read ? room : bucket_read;

        char *place;
        if (!_in_buffer.take_back(read_size, place)) [[unlikely]]
            return qb::detail::refused_growth();
        const auto ret = _in.read(place, read_size);
        if (ret >= 0)
            _in_buffer.free_back(read_size - static_cast<std::size_t>(ret));
        else
            _in_buffer.free_back(read_size); // Release entire reservation on read failure (e.g. WSAEWOULDBLOCK)
        return ret;
    }

    /**
     * @brief Remove data from the front of the input buffer
     * @param size Number of bytes to remove
     *
     * This method is typically called after processing data from the
     * input buffer to free up space.
     *
     * @note A buffer that holds fewer than `size` octets is left empty: the handler of a message may have emptied it
     *       before that message is flushed, by a `close()`.
     */
    void
    flush(std::size_t size) noexcept {
        qb::detail::consume_front(_in_buffer, size);
    }

    /**
     * @brief Handle end-of-file condition
     *
     * Resets or reorders the input buffer based on whether it contains data.
     */
    QB_MSVC_FORCEINLINE void
    eof() noexcept {
        if (!_in_buffer.size())
            _in_buffer.reset();
        else
            _in_buffer.reorder();
    }

    /**
     * @brief Close the stream
     *
     * Resets the input buffer, then disconnects the underlying transport, where it can be, and closes it.
     */
    void
    close() noexcept {
        _in_buffer.reset();
        qb::detail::end_and_close(_in);
    }
};

/**
 * @class ostream
 * @brief Output stream template class
 *
 * This template class provides output stream functionality for various
 * transport implementations. It manages an output buffer and provides
 * methods for writing data from the buffer to the underlying IO object.
 *
 * @tparam _IO_ The IO type that implements the actual transport operations
 */
template <typename _IO_>
class ostream {
public:
    /** @brief Type of the underlying transport IO */
    using transport_io_type = _IO_;

    /** @brief Type of the output buffer */
    using output_buffer_type = qb::allocator::pipe<char>;

protected:
    _IO_               _out;        /**< The underlying IO object */
    output_buffer_type _out_buffer; /**< Buffer for outgoing data */
    std::size_t        _max_write_buffer_size =
        QB_MAX_WRITE_BUFFER_SIZE; /**< Maximum allowed size for the output buffer (DoS protection). Configurable at runtime. */

public:
    /**
     * @brief Destructor
     *
     * Ensures that the stream is closed properly when destroyed.
     */
    ~ostream() noexcept {
        close();
    }

    /**
     * @brief Get the underlying transport object
     * @return Reference to the transport object
     */
    [[nodiscard]] _IO_ &
    transport() noexcept {
        return _out;
    }

    /**
     * @brief Get the underlying transport object (const version)
     * @return Const reference to the transport object
     */
    [[nodiscard]] const _IO_ &
    transport() const noexcept {
        return _out;
    }

    /**
     * @brief Get the output buffer
     * @return Reference to the output buffer
     */
    [[nodiscard]] output_buffer_type &
    out() noexcept {
        return _out_buffer;
    }

    /**
     * @brief Get the number of bytes pending for writing
     * @return Number of bytes in the output buffer
     */
    [[nodiscard]] std::size_t
    pendingWrite() const noexcept {
        return _out_buffer.size();
    }

    /**
     * @brief Write data from the output buffer to the transport
     * @return Number of bytes written on success, error code on failure
     *
     * This method is enabled only if the IO type has a compatible write method.
     * It writes the entire buffer content and adjusts or resets the buffer
     * based on the actual number of bytes written.
     */
    /**
     * @brief Write data from the output buffer to the stream
     * @return Number of bytes written, or negative value on error; 0, without calling the transport, when
     *         nothing is pending
     *
     * C++20: using requires clause instead of std::enable_if_t for cleaner syntax.
     */
    [[nodiscard]] int
    write() noexcept
    requires qb::has_write_r<_IO_, int, const char *, std::size_t>
    {
        // Nothing pending: the transport is not called (Huly QB-1176). An empty write is how a component
        // asks to be told that its output drained -- `ready_to_write()`, or `publish()` with no operand,
        // then `event::eos` -- and a transport may refuse a zero-length write: a 0-byte `send()` answers
        // 0, but a 0-byte `SSL_write()` fails, and the io layer read that failure through a stale errno,
        // retrying the write for ever or disposing a healthy connection. 0 here is the TCP outcome on
        // every transport, and the TLS socket is never handed an empty write.
        if (!_out_buffer.size()) [[unlikely]]
            return 0;
        const auto ret = _out.write(_out_buffer.begin(), _out_buffer.size());

        if (ret > 0) {
            // A partial write only advances the read cursor: `free_front()` is O(1) and `begin()`/
            // `size()` stay correct at the new offset, so the next write() resumes exactly where the
            // socket stopped. Compacting here instead would memmove every byte still pending on
            // EVERY turn, which makes draining one large payload quadratic — a 64 MB body flushed
            // 64 KiB at a time moved 32 GB and burnt 728 ms of loop time (measured), all of it
            // stolen from the actors sharing this core. What this retires is reclaimed by the next
            // `publish()`: `allocate_back()` compacts once `_begin` passes half the capacity and
            // grows otherwise, and it only grows when the bytes that stay live already fill half of
            // it. A stream published into while it drains (a permanent backlog, so every round
            // lands here) settles at ~4x the bytes in flight — and settles, it does not creep up.
            _out_buffer.free_front(static_cast<std::size_t>(ret));
            if (!_out_buffer.size()) [[likely]]
                _out_buffer.reset();
        }

        return ret;
    }

    /**
     * @brief Add data to the output buffer for later writing
     * @param data Pointer to the data to add; it may lie in this same output buffer: the copy reads it where it is once
     *             the room is made (Huly QB-1284)
     * @param size Size of the data to add
     * @return Pointer to the copied data in the output buffer, or nullptr, nothing queued: the buffer limit would be exceeded,
     *         or the system refused the memory, the last error ENOMEM (WSAENOBUFS on Windows; Huly QB-1284)
     *
     * Copies the specified data to the output buffer for later
     * transmission by the write method.
     */
    [[nodiscard]] char *
    publish(char const *data, std::size_t size) noexcept {
        if (_max_write_buffer_size < _out_buffer.size() || size > _max_write_buffer_size - _out_buffer.size()) {
            return nullptr;
        }

        char *place;
        if (!_out_buffer.take_back_from(size, data, place)) [[unlikely]] {
            static_cast<void>(qb::detail::refused_growth());
            return nullptr;
        }
        return static_cast<char *>(std::memcpy(place, data, size));
    }

    /**
     * @brief Close the stream
     *
     * Resets the output buffer, then disconnects the underlying transport, where it can be, and closes it.
     */
    void
    close() noexcept {
        quiet_if_cut_(); // dropped output: no TLS close_notify (Huly QB-1270)
        _out_buffer.reset();
        qb::detail::end_and_close(_out);
    }

private:
    /**
     * @brief A stream closed with output still queued is cut, not ended (Huly QB-1270).
     * @details A TLS transport ends its stream with a `close_notify` when it disconnects, which tells the peer that
     *          what it received is whole. Output that is dropped with the stream says otherwise: the session is ended
     *          without the alert (`quiet_shutdown()`), and the peer reads a truncated stream. Nothing on a transport
     *          that has no such end. An io object that disposes judges its stream itself (`io<>::dispose()`); this is
     *          for a stream that is closed, or destroyed, without one.
     */
    void
    quiet_if_cut_() noexcept {
        if constexpr (qb::detail::on_tls_socket<_IO_>) {
            if (_out_buffer.size() != 0)
                qb::detail::tls_part(_out).quiet_shutdown();
        }
    }
};

/**
 * @class stream
 * @brief Combined input/output stream template class
 *
 * This template class provides both input and output stream functionality
 * for various transport implementations. It inherits from istream for input
 * operations and adds output buffer management and writing methods.
 *
 * This is the primary base class for most transport implementations in the library.
 *
 * @note **Why this class duplicates `ostream`'s buffer state rather than inheriting
 *       from it.** `ostream<_IO_>` owns its own `_out` transport instance (for
 *       unidirectional output-only streams such as `transport::file` in write-only
 *       mode). `stream<_IO_>` instead reuses the `_in` transport inherited from
 *       `istream<_IO_>` for both directions (the usual bidirectional socket case).
 *       Inheriting from `ostream<_IO_>` would therefore introduce a second,
 *       unused `_out` transport object per instance. Keeping the buffer-level
 *       state (`_out_buffer` / `_max_write_buffer_size`) local here is the
 *       smallest footprint that preserves correct semantics; any change to
 *       either field must be mirrored in `ostream<_IO_>`.
 *
 * @tparam _IO_ The IO type that implements the actual transport operations
 */
template <typename _IO_>
class stream : public istream<_IO_> {
    friend std::type_identity<stream>
    qb_part_found(qb::detail::part_tag<stream>, const volatile void *) {
        return {};
    }

public:
    /** @brief Type of the underlying transport IO */
    using transport_io_type = _IO_;

    /** @brief Type of the output buffer */
    using output_buffer_type = qb::allocator::pipe<char>;

    /**
     * @brief Whether the transport is a DATAGRAM one: the bytes a read leaves unconsumed are dropped after the read.
     *
     * False for a stream: an incomplete frame waits for the bytes that complete it. `transport::udp` declares it true, and
     * the async components then drop a datagram's incomplete tail once reported (`event::pending_read`), go on after a
     * throw, and keep the socket AS IT IS when the object ends itself -- no shutdown, no FIN (Huly QB-1284): never a stream.
     */
    static constexpr bool has_reset_on_pending_read = false;

protected:
    output_buffer_type _out_buffer; /**< Buffer for outgoing data */
    std::size_t        _max_write_buffer_size =
        QB_MAX_WRITE_BUFFER_SIZE; /**< Maximum allowed size for the output buffer (DoS protection). Configurable at runtime. */

public:
    /**
     * @brief Destructor: a stream destroyed with output still queued is cut, as by `close()`.
     * @details `~istream()` closes the transport after this destructor ran -- through its own `close()`, which
     *          cannot see the output queue.
     */
    ~stream() noexcept {
        quiet_if_cut_();
    }

    /**
     * @brief Get the output buffer
     * @return Reference to the output buffer
     */
    [[nodiscard]] output_buffer_type &
    out() noexcept {
        return _out_buffer;
    }

    /**
     * @brief Get the number of bytes pending for writing
     * @return Number of bytes in the output buffer
     */
    [[nodiscard]] std::size_t
    pendingWrite() const noexcept {
        return _out_buffer.size();
    }

    /**
     * @brief Write data from the output buffer to the transport
     * @return Number of bytes written on success, error code on failure
     *
     * This method is enabled only if the IO type has a compatible write method.
     * It writes the entire buffer content and adjusts or resets the buffer
     * based on the actual number of bytes written.
     *
     * Note that this implementation uses the input IO object (_in) for writing,
     * which is suitable for bidirectional transports like sockets.
     */
    /**
     * @brief Write data from the output buffer to the transport (bidirectional version)
     * @return Number of bytes written on success, error code on failure; 0, without calling the
     *         transport, when nothing is pending
     *
     * C++20: using requires clause instead of std::enable_if_t for cleaner syntax.
     * This method is enabled only if the IO type has a compatible write method.
     * Note that this implementation uses the input IO object (_in) for writing,
     * which is suitable for bidirectional transports like sockets.
     */
    [[nodiscard]] int
    write() noexcept
    requires qb::has_write_r<_IO_, int, const char *, std::size_t>
    {
        // Nothing pending: the transport is not called -- see `ostream::write()` (Huly QB-1176).
        if (!_out_buffer.size()) [[unlikely]]
            return 0;
        const auto ret = this->_in.write(_out_buffer.begin(), _out_buffer.size());
        if (ret > 0) {
            // Advance the cursor, never relocate the tail — see the identical comment on
            // `ostream::write()` for why compacting here is quadratic and unnecessary.
            _out_buffer.free_front(static_cast<std::size_t>(ret));
            if (!_out_buffer.size()) [[likely]]
                _out_buffer.reset();
        }
        return ret;
    }

    /**
     * @brief Get the maximum allowed size for the output buffer
     * @return Maximum buffer size in bytes, or SIZE_MAX (-1) if unlimited
     */
    [[nodiscard]] std::size_t
    max_write_buffer_size() const noexcept {
        return _max_write_buffer_size;
    }

    /**
     * @brief Set the maximum allowed size for the output buffer
     * @param size Maximum buffer size in bytes, or -1 (SIZE_MAX) for unlimited
     * @note The default is `QB_MAX_WRITE_BUFFER_SIZE` (200 MiB). Setting -1
     *       (SIZE_MAX) disables the limit entirely — not recommended for
     *       network-facing components. This is a security-critical setting
     *       that prevents DoS attacks via buffer exhaustion.
     */
    void
    set_max_write_buffer_size(std::size_t size) noexcept {
        _max_write_buffer_size = size;
    }

    /**
     * @brief Add data to the output buffer for later writing
     * @param data Pointer to the data to add; it may lie in this same output buffer: the copy reads it where it is once
     *             the room is made (Huly QB-1284)
     * @param size Size of the data to add
     * @return Pointer to the copied data in the output buffer, or nullptr, nothing queued: the buffer limit would be exceeded,
     *         or the system refused the memory, the last error ENOMEM (WSAENOBUFS on Windows; Huly QB-1284)
     *
     * Copies the specified data to the output buffer for later
     * transmission by the write method.
     *
     * @note **Security:** If the buffer size would exceed `max_write_buffer_size()` after
     *       this operation, returns nullptr to prevent DoS attacks. The caller should
     *       handle this case appropriately (e.g., disconnect the connection).
     */
    [[nodiscard]] char *
    publish(char const *data, std::size_t size) noexcept {
        if (_max_write_buffer_size < _out_buffer.size() || size > _max_write_buffer_size - _out_buffer.size()) {
            return nullptr;
        }

        char *place;
        if (!_out_buffer.take_back_from(size, data, place)) [[unlikely]] {
            static_cast<void>(qb::detail::refused_growth());
            return nullptr;
        }
        return static_cast<char *>(std::memcpy(place, data, size));
    }

    /**
     * @brief Close the stream
     *
     * Resets the output buffer and closes the underlying input stream.
     */
    void
    close() noexcept {
        quiet_if_cut_(); // dropped output: no TLS close_notify (Huly QB-1270)
        _out_buffer.reset();
        static_cast<istream<_IO_> &>(*this).close();
    }

private:
    /**
     * @brief A stream closed or destroyed with output still queued is cut, not ended (Huly QB-1270).
     * @details A TLS transport ends its stream with a `close_notify` when it disconnects, which tells the peer that
     *          what it received is whole. Output that is dropped with the stream says otherwise: the session is ended
     *          without the alert (`quiet_shutdown()`), and the peer reads a truncated stream. Nothing on a transport
     *          that has no such end. An io object that disposes judges its stream itself (`io<>::dispose()`); this is
     *          for a stream that is closed, or destroyed, without one.
     */
    void
    quiet_if_cut_() noexcept {
        if constexpr (qb::detail::on_tls_socket<_IO_>) {
            if (_out_buffer.size() != 0)
                qb::detail::tls_part(this->_in).quiet_shutdown();
        }
    }
};

} // namespace qb::io

#endif // QB_IO_STREAM_H_
