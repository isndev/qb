/**
 * @file qb/io/async/protocol.h
 * @brief Protocol interfaces for message processing in the asynchronous IO framework.
 *
 * This file defines the protocol interfaces used for message processing in the
 * asynchronous IO framework. It provides base classes for implementing custom
 * protocols that can parse and process messages from IO streams.
 * These protocols are crucial for defining how raw byte streams are interpreted as
 * distinct application-level messages.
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

#ifndef QB_IO_ASYNC_PROTOCOL_H
#define QB_IO_ASYNC_PROTOCOL_H

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>
#include <qb/utility/abi.h> /* QB_ABI_ANCHOR */
#include <qb/utility/branch_hints.h>
#include <qb/utility/part.h>
#include <qb/utility/type_traits.h>

namespace qb::io {
template <typename IO>
class istream;
} // namespace qb::io

namespace qb::io::async {
template <typename Derived>
class file;

namespace detail {
/// The stream that owns the input. TCP clients and files expose their transport's input through
/// a public using-declaration. A component with none of these bases supplies its own buffer.
template <typename IO>
using stream_part_t = typename asked_part<IO, quic::client, quic::detail::session_base, tcp::client, file, qb::io::istream>::type;

/// The input a framer reads: what the class's own `in()` returns where a framer can read it, as in 3.3.0 -- a class that
/// decodes what it reads frames what it decoded (Huly QB-1284) --, the input of the stream it is built on otherwise.
struct framed_input_fn {
    template <typename IO>
    [[nodiscard]] QB_GNU_ALWAYS_INLINE constexpr decltype(auto)
    operator()(IO &io) const {
        if constexpr (requires { static_cast<bool>(io.in().begin() == io.in().end()); })
            return io.in();
        else
            return qb::detail::reach<stream_part_t<IO>>(io).in();
    }
};
inline constexpr framed_input_fn framed_input{};

struct datagram_refusal;

/// What a protocol is. `ok()` reads the low bit, which `usable` alone has: a test of the octet, as of the `bool` it was.
enum class protocol_state : std::uint8_t {
    ended   = 0, ///< `not_ok()`: its component ends
    usable  = 1, ///< it frames the next message
    refused = 2  ///< `refuse_message()`: a connection ends as for `ended`, a datagram object drops the datagram and goes on
};
} // namespace detail

/**
 * @interface IProtocol
 * @ingroup Protocol
 * @brief Base interface for all message processing protocols.
 *
 * This interface defines the essential methods that all protocol implementations
 * must provide for message framing (identifying message boundaries in a byte stream)
 * and processing.
 */
class IProtocol {
    friend struct detail::datagram_refusal; // makes the protocol of a datagram object usable again past a datagram it refused
    detail::protocol_state _status = detail::protocol_state::usable; /**< Whether the protocol is in a valid operational state. */
    bool _should_flush = true; /**< Flag indicating whether the protocol should flush the input buffer after processing a message. */

public:
    /**
     * @brief Sentinel value returned by `getMessageSize()` to indicate that the buffer
     *        does not yet contain a complete message for this protocol.
     *
     * Kept as a named constant so that callers can write
     * `if (size == IProtocol::kNoMessage)` instead of magic `0`s. It is explicitly
     * `constexpr` and evaluated at compile time.
     */
    static constexpr std::size_t kNoMessage = 0;

    /**
     * @brief Virtual destructor.
     * Ensures proper cleanup for derived protocol classes.
     */
    virtual ~IProtocol() = default;

    /**
     * @brief Determines the size of the next complete message in the input buffer.
     *
     * This method must be implemented by concrete protocols to examine the current
     * input buffer (typically accessed via the associated I/O component) and determine
     * if a complete message is available according to the protocol's framing rules.
     *
     * @return Size of the next complete message in bytes (including any headers or delimiters
     *         that are part of the message unit).
     *         Returns `IProtocol::kNoMessage` (i.e. `0`) if no complete message is yet
     *         available in the buffer, indicating more data is needed.
     *
     *         Values greater than `IProtocol::kNoMessage` must satisfy
     *         `size <= _io.pendingRead()` — the framework trusts the protocol's report
     *         and will consume exactly that many bytes on the matching `onMessage()`
     *         call.
     *
     *         Returning a value that exceeds the I/O component's configured
     *         `max_message_size()` is treated as a protocol error (the framework
     *         will disconnect with `disconnect_reason::message_too_large`; a datagram
     *         component drops that datagram, below).
     *
     * @note **Inspection Only:** This method should not consume data from the buffer; it only inspects it.
     *       The actual consumption happens when `onMessage()` is called with the returned size.
     *       It must also be **side-effect-free**: do not drive transport state
     *       machines, schedule callbacks, or call back into the I/O component from
     *       here.
     *
     * @note **Error Handling:** If the protocol detects an invalid message format during inspection
     *       (e.g., malformed header, invalid size field), it should call `not_ok()` to mark itself
     *       as invalid. The I/O component will then detect this and trigger appropriate error handling.
     *
     * @note **Performance:** This method is called frequently in the hot path (potentially for every
     *       event loop iteration when data is available). Implementations should be optimized for speed
     *       and avoid unnecessary allocations or complex computations.
     *
     * @note **Message Size Limits:** The I/O component enforces a maximum message size (`QB_MAX_MESSAGE_SIZE`)
     *       to prevent DoS attacks. If a protocol returns a size exceeding this limit, the I/O component
     *       will automatically mark the protocol as `not_ok()` and trigger disconnection with
     *       `disconnect_reason::message_too_large` (`-2`).
     *
     * @note **Datagrams** (Huly QB-1381): a component on a datagram transport serves every peer on one socket. A datagram
     *       refused here -- `not_ok()`, whatever size is answered, or a size past `max_message_size()`, or past what is
     *       pending where `should_flush()` is true, the size a count of octets -- is dropped from there and counted
     *       (`transport::udp::dropped_reads()`), the protocol is `reset()` and `ok()` again, and the next datagram is served.
     */
    virtual std::size_t getMessageSize() noexcept = 0;

    /**
     * @brief Processes a complete message that has been identified in the input buffer.
     *
     * This method is called by the framework when `getMessageSize()` has returned a non-zero size.
     * The implementation should process the message of the given `size` starting from the
     * beginning of the current input buffer. After processing, the derived I/O component
     * is usually responsible for flushing these `size` bytes from its input buffer.
     *
     * @param size The size of the complete message to process, as determined by `getMessageSize()`.
     *
     * @note **Error Handling:** If the protocol encounters an error during message processing
     *       (e.g., invalid message format, parsing failure), it should call `not_ok()` to mark
     *       itself as invalid. This will cause the I/O component to detect the error and trigger
     *       a disconnection with appropriate error reporting via `event::disconnected`. A message that was
     *       framed and cannot be decoded is refused by `refuse_message()`: the same for a connection, that
     *       datagram alone for a component on a datagram transport (Huly QB-1423).
     *
     * @note **Message Dispatch:** The protocol should typically dispatch the parsed message
     *       to a handler in its associated I/O component (e.g., by calling `_io.on(MyProtocol::message{...})`).
     *
     * @note **A handler that throws** (Huly QB-1283): not `noexcept`, so what the handler -- or the protocol --
     *       throws reaches the io's read loop, which contains it: logged at WARN with its `what()`, the message
     *       flushed, a connection ended as if the handler had called `disconnect(disconnect_reason::handler_error)`
     *       (`-4`); a datagram io drops the rest of that datagram and goes on, a file watcher skips that message and
     *       reads on -- both `reset()` the protocol. It was `noexcept`, and a throw terminated the process. An
     *       override that declares `noexcept` still compiles, and still terminates on a throw: declare none.
     *
     * @note **Thread Safety:** This method is called from the event loop within a single VirtualCore
     *       (single-threaded context), so no synchronization is needed. However, the protocol
     *       should ensure that message processing is atomic and does not leave the protocol
     *       in an inconsistent state if an error occurs.
     */
    virtual void onMessage(std::size_t size) = 0;

    /**
     * @brief Resets the internal state of the protocol.
     *
     * This method should be called to clear any partial parsing state, preparing the protocol
     * to start parsing a new message from a fresh state. This is important after errors,
     * disconnections, or when switching protocols.
     *
     * @note **Error Recovery:** After calling `reset()`, the protocol's status (`ok()`) is not
     *       automatically restored. If the protocol was marked as `not_ok()`, it will remain
     *       in that state. To fully recover, a new protocol instance should typically be created.
     *
     * @note **Usage:** This method is typically called:
     *       - When switching to a new protocol instance
     *       - After a disconnection to prepare for reconnection
     *       - At the end of every datagram, and in `start()`, by a component on a datagram transport (Huly QB-1381)
     *       - When explicitly resetting the protocol state (though this is less common)
     *
     * @note **Implementation:** Derived protocols should reset all internal parsing state,
     *       including any partial message buffers, state machines, or parsing flags.
     *       However, configuration settings (like `_should_flush`) should typically be preserved.
     */
    virtual void reset() noexcept = 0;

public:
    /**
     * @brief Checks if the protocol is in a valid operational state.
     * @return `true` if the protocol is considered okay and can continue processing,
     *         `false` if it has encountered an unrecoverable error or has been marked as not okay.
     */
    [[nodiscard]] bool
    ok() const noexcept {
        return (static_cast<unsigned>(_status) & static_cast<unsigned>(detail::protocol_state::usable)) != 0u;
    }

    /**
     * @brief Marks the protocol as being in an invalid or non-operational state.
     * @details This method can be called by the protocol implementation (or externally)
     *          to indicate that it has encountered an unrecoverable parsing error or that
     *          the connection should be closed after processing any pending data.
     *          The I/O component might check this status via `ok()`.
     *
     * @note **Error Handling:** When a protocol calls `not_ok()`, the I/O component will
     *       detect this during message processing (via `protocol->ok()`) and trigger
     *       a disconnection with `disconnect_reason::protocol_error` (`-1`) -- called outside a handler too, at the next
     *       event of the component. The `event::disconnected` event will be dispatched to the actor, allowing it to handle
     *       the error appropriately. An `io<>` that has output queued delivers it first, and then tells `0`.
     *
     * @note **Usage:** Protocols should call `not_ok()` when they encounter:
     *       - Invalid message format that cannot be recovered
     *       - Parsing errors that indicate protocol violation
     *       - Security violations (e.g., unauthorized access attempts)
     *       - Any condition that requires connection termination
     *
     * @note **Recovery:** Once `not_ok()` is called, the protocol cannot be recovered.
     *       The I/O component will initiate disconnection. If recovery is needed,
     *       a new protocol instance should be created via `switch_protocol()`. Called in `getMessageSize()` on a
     *       datagram component, it refuses that datagram alone (`getMessageSize()`). In `onMessage()` it ends that
     *       component too: `refuse_message()` is the call that refuses the datagram there.
     *
     * @note **Virtual (Null-Object):** `virtual` so the shared `NoProtocol` sentinel can override it
     *       as a no-op — a null protocol has nothing to invalidate, and the process-wide sentinel must
     *       stay immutable / thread-safe. `not_ok()` is only ever called on error/teardown paths (never
     *       the steady-state framing loop), so the dispatch is off the hot path. A real protocol uses
     *       this base implementation unchanged.
     */
    virtual void
    not_ok() noexcept {
        _status = detail::protocol_state::ended;
    }

    /**
     * @brief Sets the flag indicating whether the protocol should flush the input buffer after processing a message.
     * @param should_flush `true` if the protocol should flush the input buffer after processing a message, `false` otherwise.
     */
    void
    set_should_flush(bool should_flush) noexcept {
        _should_flush = should_flush;
    }

    /**
     * @brief Gets the flag indicating whether the protocol should flush the input buffer after processing a message.
     * @return `true` if the protocol should flush the input buffer after processing a message, `false` otherwise.
     */
    bool
    should_flush() const noexcept {
        return _should_flush;
    }

protected:
    /**
     * @brief Refuses the message `onMessage()` was handed: it was framed, and it cannot be decoded.
     * @details Called in `onMessage()`, which then returns without calling a handler. The protocol is `not_ok()`, by that
     *          function, and a connection ends as it does for it: `disconnect_reason::protocol_error`. A datagram component
     *          (`transport::udp`) serves every peer through one socket: the refusal is its sender's alone, as one made in
     *          `getMessageSize()` is. What is left of the datagram is dropped, the drop is counted
     *          (`transport::udp::dropped_reads()`), the protocol is `reset()` and `ok()` again, and the next datagram is
     *          served (Huly QB-1423). `qb::protocol::json` and `json_packed` refuse a message this way.
     * @note It refuses a message, never an end: a protocol that is `not_ok()` already -- its handler ended it -- stays so,
     *       and its component ends.
     */
    void
    refuse_message() noexcept {
        if (!ok())
            return;
        not_ok();
        if (_status == detail::protocol_state::ended) // an override may keep the protocol usable
            _status = detail::protocol_state::refused;
    }
};

/**
 * @class NoProtocol
 * @ingroup Protocol
 * @brief Null-Object protocol: the sentinel an I/O component points `_protocol` at when it has no
 *        real protocol (freshly constructed, or after `clear_protocols()`).
 *
 * @details Keeping `_protocol` **never null** removes every per-message null check from the hot
 *          read/processing path:
 *          - `getMessageSize()` always reports `kNoMessage`, so the framing loop
 *            `while (_protocol->getMessageSize() > 0)` exits immediately — no frame is ever
 *            dispatched to the Null protocol;
 *          - `ok()` is permanently `false` (the ctor calls `not_ok()`), so the existing
 *            `!_protocol->ok()` guards treat "no protocol" exactly like a not-ok protocol
 *            (stop / disconnect) — identical behaviour to the old `_protocol == nullptr`, with no
 *            extra branch.
 *
 *          `protocol()` accessors return the (never-null) active protocol — the sentinel itself when
 *          none is set. The rare spot that must distinguish "no real protocol" (the raw-passthrough
 *          branch) compares `protocol == no_protocol()` (a plain pointer test, no vtable, no null);
 *          everything else just uses the protocol polymorphically.
 *
 *          A single, process-wide, **immutable** instance is shared (see `no_protocol()`),
 *          constructed once as not-ok + no-flush and never mutated afterwards. This is enforced by the
 *          Null-Object overrides rather than by callers special-casing the sentinel: `getMessageSize()`
 *          returns `kNoMessage` (the framing loop never enters), and `not_ok()` is a **no-op** (a null
 *          protocol has nothing to invalidate). So every write site — the in-loop framing error path
 *          and `close_after_deliver()` — can call `_protocol->not_ok()` unconditionally; on the
 *          sentinel it does nothing, leaving the shared instance untouched and safe across VirtualCore
 *          threads, with no `== no_protocol()` guard on the call. (The ctor sets the not-ok state via
 *          `IProtocol::not_ok()` explicitly, since the virtual `not_ok()` would otherwise dispatch to
 *          this no-op override during construction.)
 */
class NoProtocol final : public IProtocol {
public:
    NoProtocol() noexcept {
        // Call the BASE not_ok() explicitly: the virtual not_ok() below is a no-op, and during
        // construction a plain `not_ok()` would dispatch to it (dynamic type is NoProtocol here),
        // leaving the state usable and breaking the "sentinel is permanently not-ok" invariant.
        IProtocol::not_ok();     // ok() == false → "no usable protocol"
        set_should_flush(false); // nothing to flush
    }
    std::size_t
    getMessageSize() noexcept override {
        return kNoMessage; // no message is ever available → the framing loop never enters
    }
    void
    onMessage(std::size_t) noexcept override {}
    void
    reset() noexcept override {}
    // Null-Object: a null protocol has nothing to invalidate. Overriding not_ok() as a no-op keeps the
    // shared, process-wide sentinel immutable (and thus thread-safe) without any caller-side guard, so
    // `_protocol->not_ok()` is safe to call unconditionally on every protocol, real or sentinel.
    void
    not_ok() noexcept override {}
};

/**
 * @brief The shared, immutable Null-Object protocol sentinel.
 * @return A pointer to the single process-wide `NoProtocol`. Never null; never mutated after
 *         construction, so safe to share across threads.
 */
[[nodiscard]] QB_ABI_ANCHOR inline IProtocol *
no_protocol() noexcept {
    static NoProtocol instance;
    return &instance;
}

namespace detail {
/// A protocol that refused one datagram takes the next one (Huly QB-1381): `ok()` again, its partial state cleared. For the
/// async layer alone, and for a protocol of the object's own: the shared `NoProtocol` is no one's to change.
struct datagram_refusal {
    /// Whether `protocol` refused the message it was handed (`refuse_message()`, Huly QB-1423), rather than ended.
    [[nodiscard]] static bool
    in_on_message(IProtocol const &protocol) noexcept {
        return protocol._status == protocol_state::refused;
    }
    static void
    forget(IProtocol &protocol) noexcept {
        protocol.reset();
        protocol._status = protocol_state::usable;
    }
};

/// Befriended by a protocol whose component names no `base_io_t` it may read: no one.
struct no_protocol_friend;
} // namespace detail

/**
 * @class AProtocol
 * @ingroup Protocol
 * @brief Abstract base class for I/O-component-aware protocols (CRTP).
 *
 * This template class extends the `IProtocol` interface and is designed to be used with the Curiously Recurring Template
 * Pattern (CRTP). It gives the protocol a reference (`_io`) to its I/O component (`_IO_`), through which the protocol
 * reads the component's buffers and dispatches parsed messages to its handlers. A protocol its component names `Protocol`
 * is constructed DURING that component's construction -- its base attaches it, before the derived constructor has run --:
 * the protocol's constructor keeps the reference and touches nothing of the component.
 *
 * @tparam _IO_ The I/O component type (e.g., `MyTcpSession`) that this protocol works with.
 *              This `_IO_` type is expected to provide access to input/output buffers (e.g., `_io.in()`, `_io.out()`)
 *              and an `on(typename ProtocolType::message&&)` handler for received messages.
 */
template <typename _IO_>
class AProtocol : public IProtocol {
    // Asked in the protocol's own scope: a component may keep the name private and befriend its protocol.
    template <typename Component>
    static std::type_identity<typename Component::base_io_t> qb_protocol_friend(int);
    template <typename Component>
    static std::type_identity<detail::no_protocol_friend> qb_protocol_friend(...);

    /**
     * @brief The class the component names `base_io_t` reads what the protocol protects, `_io` among it: qb's io base, or
     *        one of the program's.
     * @details No one does where that is no type, or one the protocol may not name, nor where the component is still
     *          incomplete as its protocol is instantiated: a class is instantiated once, so its friend is the one seen
     *          there (g++ 16 warns of it, -Wsfinae-incomplete). Dispatch asks for none: it calls the public interface of `IProtocol`.
     */
    friend typename decltype(qb_protocol_friend<_IO_>(0))::type;

protected:
    _IO_ &_io; /**< Reference to the I/O component instance that this protocol is associated with. */

    /**
     * @brief Default constructor is deleted to ensure an I/O component is always associated.
     */
    AProtocol() = delete;

    /**
     * @brief Constructor that associates the protocol with an I/O component: it KEEPS the reference, as a derived one must.
     * @param io The I/O component (`_IO_&`) that will use this protocol: under construction when its base attaches a `Protocol`.
     */
    AProtocol(_IO_ &io) noexcept
        : _io(io) {}

    /**
     * @brief Virtual destructor.
     */
    virtual ~AProtocol() = default;

    // Pure virtual methods inherited from IProtocol, to be implemented by concrete protocols.

    /**
     * @brief Determines the size of the next complete message in the input buffer of the associated I/O component.
     * @return Size of the next complete message in bytes, or `0` if not enough data is available.
     * @details Concrete protocols must implement this to define their message framing logic by inspecting `this->_io.in()`.
     * @see IProtocol::getMessageSize()
     */
    virtual std::size_t getMessageSize() noexcept = 0;

    /**
     * @brief Processes a complete message from the input buffer of the associated I/O component.
     * @param size The size of the complete message to process.
     * @details Concrete protocols must implement this to parse the message and typically call `this->_io.on(typename
     * ConcreteProtocol::message{...})`. Not `noexcept`: what it throws ends a connection with
     * `disconnect_reason::handler_error`; a datagram io or a file watcher goes on (Huly QB-1283,
     * IProtocol::onMessage()).
     * @see IProtocol::onMessage()
     */
    virtual void onMessage(std::size_t size) = 0;

    /**
     * @brief Resets the internal parsing state of the protocol.
     * @see IProtocol::reset()
     */
    virtual void reset() noexcept = 0;
};

namespace detail {

/**
 * @class protocol_list
 * @ingroup Protocol
 * @brief The protocols an I/O component owns, and those a dispatch retired until it returns (Huly QB-1278).
 * @details The owner behind `switch_protocol()` / `clear_protocols()` in `input`, `io` and `buffered_io`.
 *          `clear_protocols()` ends every protocol the component owns. Called while the read loop dispatches a
 *          message -- from a protocol's `onMessage()`, from the handler it hands the message to, or from anything
 *          those call -- destroying them at once freed the protocol whose `onMessage()` was still running, which
 *          qbm-http's WebSocket and HTTP/1.1 protocols and qbm-redis's touch after their handler. `clear(true)`
 *          retires them instead: they stay owned here, out of reach (the active protocol is already the NoProtocol
 *          sentinel, or the one switched in after the clear), and the read loop ends them with `end_dispatch()`
 *          once the dispatch has returned. `clear(false)`, outside a dispatch, ends them before it returns. A
 *          protocol switched in after the clear is kept: only the ones owned when it was called end.
 *
 *          They end one at a time, front to back (switch order), each out of the list before its destructor runs,
 *          so a destructor that calls back into its component finds the list consistent: `switch_protocol()`
 *          installs a protocol that is kept, `clear_protocols()` joins the clear under way. Retired protocols end
 *          with the component's dispatch flag set for the duration -- what such a destructor saw when the clear
 *          destroyed at once -- so `disconnect_now()` leaves its teardown to the event `disconnect()` fed. Ending
 *          entries mean a clear is under way (a dispatch on the stack, or a destructor running), so a clear that
 *          finds some joins it rather than destroying under it. The component's own end is such a clear, the last one:
 *          it goes on until none is left, what a destructor switches in then included.
 *
 *          A component also runs member functions of its protocol OUTSIDE the read loop, and opens a `pass` across
 *          them: a clear under a pass retires too, and the outermost of the passes and the read pass on the stack
 *          ends what was retired. The dispatch flag is the read pass's own -- nothing lowers it under one, a handler
 *          that re-arms its component (`start()`, `reset_io_state()`) included, which is also what keeps the loop
 *          from dispatching a component under its own `onMessage()`. It is raised in one other place, around the
 *          END of retired protocols (above), where no slicing loop is running any more: `ending()` tells the two
 *          apart, for what a destructor asks of its component that a slicing loop would pick up when its handler
 *          returns (`resume_reading()`). And a dispatch the component REFUSES under its raised flag is lost when
 *          that flag is an ending's -- a destructor ran the loop --: no slicing loop follows to make good what the
 *          dispatch was for. The component says what it refuses (`dispatch_refused()`), the list keeps it for the
 *          length of the ending and hands it back (`protocols_ended()`), and the component asks the loop again.
 *
 *          A component its handlers may destroy (`destructible_in_handlers`) has its protocols ended under a frame of it
 *          -- the one of its dispatch (`end_framed_dispatch()`), of its clear (`clear()` with a mark), of its pass
 *          (`framed_pass`) --, whose mark is read after each destructor: a destructor that destroyed the component, or
 *          ran what did, ends the ending there, and nothing of the component or of this list is read again.
 */
class protocol_list {
    // 24 octets, what a vector of them alone takes: its count and its room are read as numbers of 32 bits, and the two
    // the read pass and the passes need lie where a vector keeps the other half of two pointers. An io object is no
    // larger for what this list knows.
    std::unique_ptr<IProtocol *[]> _owned; /**< The protocols owned, each deleted here: the first `_count` of `_room`. */
    std::uint32_t                  _count  = 0u;
    std::uint32_t                  _room   = 0u;
    std::uint32_t                  _ending = 0u; /**< Leading entries of `_owned` a clear ended: retired, or being destroyed. */
    std::uint32_t                  _passes = 0u; /**< The passes alive: the component's (`pass`), and the ending's own. */

    /// What end_retired() leaves in `_passes` while it destroys: the ending is a pass of its own, the last one.
    static constexpr std::uint32_t ending_pass = 0x80000000u;
    /// Beside it: what the component refused to be dispatched for (four bits of its own), kept for an ending's length.
    static constexpr std::uint32_t refused_mask  = 0x78000000u;
    static constexpr unsigned      refused_shift = 27u;
    /// Below them, the passes counted under it: a pass or the ending of a component its protocols' destructors may
    /// destroy (`destructible_in_handlers`) is alive -- `framed_pass`, the `end_retired()` that takes a mark, which set
    /// it and take it off. Such a component destroyed under them is no pass that outlived it: their frames tell them.
    static constexpr std::uint32_t framed = 0x04000000u;

    /// Room for one more. The list is as it was where the memory is refused.
    QB_NOINLINE void
    widen() {
        const std::uint32_t            room = _room == 0u ? 1u : 2u * _room;
        std::unique_ptr<IProtocol *[]> wider(new IProtocol *[room]);
        std::copy_n(_owned.get(), _count, wider.get());
        _owned = std::move(wider);
        _room  = room;
    }

    /// The first protocol, out of the list.
    [[nodiscard]] std::unique_ptr<IProtocol>
    take_first() noexcept {
        std::unique_ptr<IProtocol> first(_owned[0]);
        std::copy(_owned.get() + 1, _owned.get() + _count, _owned.get());
        --_count;
        return first;
    }

    /// Gives the memory of an empty list back.
    void
    release_if_empty() noexcept {
        if (_count == 0u) {
            _owned.reset();
            _room = 0u;
        }
    }

    QB_NOINLINE void
    destroy_ending() noexcept {
        while (_ending != 0u) {
            std::unique_ptr<IProtocol> first = take_first();
            --_ending;
            first.reset(); // may switch_protocol() / clear_protocols() on the component: the list is consistent here
        }
        release_if_empty();
    }

    /// `destroy_ending()` for a component its protocols' destructors may destroy (`destructible_in_handlers`): `mark` --
    /// a frame of it the caller holds -- is read after each destructor. Set, the list went with its component, and
    /// nothing of it is read again: false.
    template <typename Mark>
    QB_NOINLINE bool
    destroy_ending(Mark const &mark) noexcept {
        while (_ending != 0u) {
            std::unique_ptr<IProtocol> first = take_first();
            --_ending;
            first.reset(); // program code: what it runs -- a loop, a handler -- may destroy the component
            if (mark.destroyed()) [[unlikely]]
                return false;
        }
        release_if_empty();
        return true;
    }

    // The cold half of end_dispatch(), out of line: it takes the owner alone and returns nothing, and reaches the list
    // and the flag through the owner's members, so the read pass computes nothing for it and keeps its registers.
    template <auto List, auto Flag, typename Owner>
    QB_NOINLINE static void
    end_retired(Owner &owner) noexcept {
        protocol_list &list = owner.*List;
        // A pass the component opened is alive -- this read pass ran under it, through a loop pass its code made --:
        // the protocols end when THAT pass returns, not under it.
        if (list._passes != 0u)
            return;
        bool      &in_dispatch = owner.*Flag;
        const bool outer       = in_dispatch;
        in_dispatch            = true;
        list._passes |= ending_pass; // none is alive here (above): the ending is one, and says so (`ending()`)
        list.destroy_ending();
        const std::uint32_t refused = (list._passes & refused_mask) >> refused_shift;
        list._passes &= ~(ending_pass | refused_mask);
        in_dispatch = outer;
        // A dispatch the component refused while they ended -- a destructor ran the loop under the raised flag -- is
        // handed back: no slicing loop follows an ending to make good what it was for.
        if (refused != 0u) [[unlikely]] {
            if constexpr (told<Owner>)
                owner.protocols_ended(refused);
        }
    }

    /// `end_retired()` for a component its protocols' destructors may destroy (`destructible_in_handlers`), under a
    /// frame of it (`mark`), read after each destructor: false once the component is gone -- nothing of it, its list or
    /// its flag is read after that.
    template <auto List, auto Flag, typename Owner, typename Mark>
    QB_NOINLINE QB_COLD static bool
    end_retired(Owner &owner, Mark const &mark) noexcept {
        protocol_list &list = owner.*List;
        if (list._passes != 0u)
            return true;
        bool      &in_dispatch = owner.*Flag;
        const bool outer       = in_dispatch;
        in_dispatch            = true;
        list._passes |= ending_pass | framed;
        if (!list.destroy_ending(mark)) [[unlikely]]
            return false;
        const std::uint32_t refused = (list._passes & refused_mask) >> refused_shift;
        list._passes &= ~(ending_pass | refused_mask | framed);
        in_dispatch = outer;
        if (refused != 0u) [[unlikely]] {
            if constexpr (told<Owner>)
                owner.protocols_ended(refused);
        }
        return true;
    }

    /// The cold half of `end_framed_dispatch()`, out of line as `end_retired()` is: the mark of the frame the component
    /// is under, read as its retired protocols begin to end.
    template <auto List, auto Flag, typename Mark, typename Owner>
    QB_NOINLINE static bool
    end_framed(Owner &owner) noexcept {
        const Mark mark{owner};
        return end_retired<List, Flag>(owner, mark);
    }

public:
    protocol_list() = default;
    /// A pass holds a reference to its component: one that outlives it writes into freed memory when it returns. Not a
    /// pass, nor an ending, of a component its frames tell of its destruction (`framed`).
    /// The protocols end as in a clear, front to back, the order they were switched in. A destructor may call the
    /// component back: what it switches in ends here too, and a clear it makes, a dispatch or a pass that ends under it,
    /// destroys nothing, for this end is the outermost pass.
    ~protocol_list() noexcept {
        assert((_passes == 0u || (_passes & framed) != 0u)
               && "a protocol_pass() outlived its component: a pass is one call's scope -- or a protocol's "
                  "destructor destroyed the component that was ending it");
        _passes = 1u;
        // The count and the array are read again after each destructor, for what it switched in.
        for (std::uint32_t at = 0u; at != _count; ++at)
            delete _owned[at];
    }
    protocol_list(protocol_list const &)            = delete; // `_ending` counts entries of this very list: never copied nor moved
    protocol_list &operator=(protocol_list const &) = delete;

    /// Takes ownership of `protocol`, behind any ending ones.
    void
    push_back(std::unique_ptr<IProtocol> &&protocol) {
        if (_count == _room)
            widen();
        _owned[_count++] = protocol.release();
    }

    /// Ends every protocol owned: before it returns, or -- `in_dispatch` -- once the running dispatch has returned.
    /// A clear that finds others ending joins them.
    void
    clear(bool in_dispatch) noexcept {
        const bool joining = _ending != 0u;
        _ending            = _count;
        if (in_dispatch || joining || _passes != 0u)
            return;
        destroy_ending();
    }

    /// `clear()` for a component its protocols' destructors may destroy (`destructible_in_handlers`), under a frame of it
    /// (`mark`): what ends before this returns ends as `destroy_ending(mark)` ends it.
    template <typename Mark>
    void
    clear(bool in_dispatch, Mark const &mark) noexcept {
        const bool joining = _ending != 0u;
        _ending            = _count;
        if (in_dispatch || joining || _passes != 0u)
            return;
        static_cast<void>(destroy_ending(mark));
    }

    /// Whether `Owner` is told what it refused during an ending (`protocols_ended(std::uint32_t)`). Asked here, where
    /// the list's friends are known: an owner that means to be told asserts on it -- a member the list cannot name
    /// would be skipped without a word.
    template <typename Owner>
    static constexpr bool told = requires(Owner &owner, std::uint32_t refused) { owner.protocols_ended(refused); };

    /// The component refused a dispatch under its raised flag. Under a read pass the slicing loop makes good, when
    /// the handler returns, what the component itself had asked that dispatch for; under an ending nothing does:
    /// `what` -- four bits of the component's own -- is kept, and handed back once the ending is over
    /// (`protocols_ended()`).
    void
    dispatch_refused(std::uint32_t what) noexcept {
        if (ending())
            _passes |= (what << refused_shift) & refused_mask;
    }

    /// Whether retired protocols are ending right now. The dispatch flag is raised around that as it is under a read
    /// pass, but no slicing loop is running any more: nothing picks up, when a destructor returns, what it asked of
    /// its component -- a `resume_reading()` asks the loop, as it does from anywhere else.
    [[nodiscard]] bool
    ending() const noexcept {
        return (_passes & ending_pass) != 0u;
    }

    /// Ends the protocols retired during the dispatch that just returned, `owner.*Flag` (the component's dispatch flag)
    /// set while they end; passes `result` through. `owner.*List` is this list. The read pass pays one load and one
    /// branch for it, nothing else (Huly QB-1278).
    template <auto List, auto Flag, typename Owner>
    [[nodiscard]] bool
    end_dispatch(bool result, Owner &owner) noexcept {
        if (_ending != 0u) [[unlikely]] // the attribute: through qb::unlikely(), clang laid the cold call out inline
            end_retired<List, Flag>(owner);
        return result;
    }

    /// `end_dispatch()` for a component its protocols' destructors may destroy (`destructible_in_handlers`): they end
    /// under the frame of the dispatch -- its mark (`Mark`, made of the component as they begin to end) read after each
    /// destructor. False once the component is gone: its caller reads its frame before anything of it. The read pass
    /// pays what it pays for `end_dispatch()`: one load, one branch, and the cold call takes the owner alone.
    template <auto List, auto Flag, typename Mark, typename Owner>
    [[nodiscard]] bool
    end_framed_dispatch(bool result, Owner &owner) noexcept {
        if (_ending != 0u) [[unlikely]] {
            if (!end_framed<List, Flag, Mark>(owner)) [[unlikely]]
                return false;
        }
        return result;
    }

    /**
     * @brief A pass the component opens: while one is alive, `clear()` retires (Huly QB-1278).
     * @details What a component's `protocol_pass()` returns. Code that runs a protocol's member function outside the
     *          read loop's dispatch -- from `on(event::pending_write&&)`, a timer, a call the application makes --
     *          and from which application code can be reached holds one for as long as that member function may be
     *          on the stack. Passes nest, with each other and with the read loop's: the protocols a clear retired
     *          end when the OUTERMOST returns. A pass that returns ends them itself unless a read pass is on the
     *          stack (`owner.*Flag`: the read pass's own flag, which nothing else lowers), which then ends them in
     *          its `end_dispatch()`; a read pass that returns under a pass leaves them to it. They end with the
     *          component's dispatch flag set, as any retired protocol.
     *
     *          One call's scope: an automatic object of the function that runs the protocol. It holds a reference
     *          to its component, not a share, and counts for as long as it lives -- kept past that call, or across
     *          a coroutine's suspension, it would retire every clear until it died and write into its component
     *          after it. The type refuses a copy, a move and an unqualified `new`; it cannot refuse a pass placed in another
     *          object that outlives the call (an `optional`, a member, a coroutine's frame). A build with
     *          assertions stops when a component is destroyed under one.
     */
    template <auto List, auto Flag, typename Owner>
    class [[nodiscard]] pass {
        Owner &_owner;

    public:
        explicit pass(Owner &owner) noexcept
            : _owner(owner) {
            ++(_owner.*List)._passes;
        }
        pass(pass const &)                       = delete;
        pass        &operator=(pass const &)     = delete;
        static void *operator new(std::size_t)   = delete; // one call's scope: never kept
        static void *operator new[](std::size_t) = delete;

        ~pass() noexcept {
            protocol_list &list = _owner.*List;
            // The outermost pass ends what was retired, unless a read pass is on the stack: that one does.
            if (--list._passes == 0u && list._ending != 0u && !(_owner.*Flag)) [[unlikely]]
                end_retired<List, Flag>(_owner);
        }
    };

    /**
     * @brief The pass of a component its handlers and its protocols' destructors may destroy
     *        (`destructible_in_handlers`): a `pass` that is also a frame of the component (`Frame`).
     * @details What the call a pass is held across runs -- a protocol's member function, the handler it reaches, a loop
     *          run -- may destroy the component: its frame says so as the pass ends, which then reads nothing of it. The
     *          protocols the pass ends at its end are ended under that frame, its mark read after each destructor. The
     *          frame is made before the pass counts, and ends after it. A pass may survive its component, but must
     *          end before its enclosing frame. A build with assertions checks this as that frame returns.
     */
    template <auto List, auto Flag, typename Owner, typename Frame>
    class [[nodiscard]] framed_pass {
        Frame  _frame; ///< first: made before the pass counts, ended after it
        Owner &_owner;

    public:
        /// `object`: the component, as its frame is made of it (the class named to its io template).
        template <typename Object>
        framed_pass(Owner &owner, Object &object) noexcept
            : _frame(object)
            , _owner(owner) {
            protocol_list &list = _owner.*List;
            list._passes        = (list._passes + 1u) | framed;
        }
        framed_pass(framed_pass const &)            = delete;
        framed_pass &operator=(framed_pass const &) = delete;
        static void *operator new(std::size_t)      = delete; // one call's scope: never kept
        static void *operator new[](std::size_t)    = delete;

        ~framed_pass() noexcept {
            if (_frame.destroyed()) [[unlikely]]
                return; // the component went under the pass: nothing of it is read
            protocol_list &list = _owner.*List;
            if (--list._passes != framed)
                return; // another pass, or the ending, is alive
            list._passes = 0u;
            // The outermost pass ends what was retired, unless a read pass is on the stack: that one does.
            if (list._ending != 0u && !(_owner.*Flag)) [[unlikely]]
                static_cast<void>(end_retired<List, Flag>(_owner, _frame));
        }
    };
};

} // namespace detail

} // namespace qb::io::async

#endif // QB_IO_ASYNC_PROTOCOL_H