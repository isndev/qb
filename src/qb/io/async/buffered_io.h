/**
 * @file qb/io/async/buffered_io.h
 * @brief Protocol/buffer core for logical asynchronous I/O streams.
 */

#ifndef QB_IO_ASYNC_BUFFERED_IO_H_
#define QB_IO_ASYNC_BUFFERED_IO_H_

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <vector>
#include <qb/io/config.h>
#include <qb/io/async/event/all.h>
#include <qb/io/async/protocol.h>
#include <qb/io/async/teardown.h>
#include <qb/utility/branch_hints.h>
#include <qb/utility/part.h>
#include <qb/utility/type_traits.h>

namespace qb::io {
template <typename IO>
class stream;
} // namespace qb::io

namespace qb::io::async {
namespace detail {
/// An istream alone leaves the write queue to the component.
template <typename IO>
using write_part_t = qb::detail::part_t<IO, quic::client, quic::detail::session_base, qb::io::stream>;
} // namespace detail

namespace quic {
template <typename Derived, typename StreamSession>
class io_handler;

namespace detail {
/// Whether a class the registry serves is carried by qb's endpoint, reached as its public base: read from its BASES,
/// never from a name looked up in the class. A program's class may have member types of any name -- `own_frame`,
/// `own_call`, `call_scope`, `handler_frame` among them, public or private --, and a lookup in it finds those before the
/// endpoint's (Huly QB-1284: the registry built the program's type in place of a frame, or no longer compiled). A
/// registry on no endpoint of qb's has no frame, no call and no window of an endpoint, as in 3.3.0.
template <typename T>
inline constexpr bool on_qbs_endpoint = qb::detail::derives_from<endpoint, T> && std::is_convertible_v<T *, endpoint *>;

/// Whether a session's server is on qb's registry, reached as its public base: one that is not -- a class of the
/// program's own, or one that keeps the registry to itself -- is told of an end by the ids alone, as in 3.3.0.
template <typename T>
inline constexpr bool on_qbs_registry = [] {
    static_assert(qb::detail::complete_class<T>, "qb::detail::part: a class is asked for its bases where it is complete");
    return requires { requires !std::is_void_v<qb::detail::found_part<T, io_handler>>; };
}();

/// A facade can forward its two-id notification after registering a successor. Save the caller for
/// that synchronous call only. Nested notifications restore the outer caller even on an exception.
/// The inherited overload needs no such scope: the registry already checked identity on its way in.
/// A call's local, and nothing else: no `new`, no copy, no move -- the calls end innermost first, each taking itself off the
/// registry's chain, and one that ended out of its turn left a frame that is gone on it.
template <typename Registry>
struct disposal {
private:
    friend Registry;

    Registry                                     *registry;
    disposal                                     *previous;
    std::uint64_t                                 connection_id;
    std::uint64_t                                 stream_id;
    std::shared_ptr<typename Registry::IOSession> keep;

public:
    disposal(Registry &owner, void const *object, std::uint64_t connection, std::uint64_t stream) noexcept
        : registry(std::addressof(owner))
        , previous(owner.qb_registry_._disposing)
        , connection_id(connection)
        , stream_id(stream)
        , keep(Registry::qb_registry_::owner_of(owner, connection, stream)) {
        // Pin a matching entry so its address cannot be recycled during the callback.
        if (keep.get() != object)
            keep.reset();
        chain(owner);
    }

private:
    void
    chain(Registry &owner) noexcept {
        // GCC's dangling-pointer warning is a false positive here. The destructor unlinks this stack
        // frame on every exit, including when the callback throws.
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#endif
        owner.qb_registry_._disposing = this;
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic pop
#endif
    }

public:
    /// A whole clear's: it hears the registry's end, and pins no session. Under a disposal, that one's pin goes on answering.
    explicit disposal(Registry &owner) noexcept
        : registry(std::addressof(owner))
        , previous(owner.qb_registry_._disposing)
        , connection_id(previous ? previous->connection_id : ~std::uint64_t{0}) // no stream's key
        , stream_id(previous ? previous->stream_id : ~std::uint64_t{0})
        , keep(previous ? previous->keep : nullptr) {
        chain(owner);
    }
    disposal(disposal const &)               = delete;
    disposal &operator=(disposal const &)    = delete;
    disposal(disposal &&)                    = delete;
    disposal    &operator=(disposal &&)      = delete;
    static void *operator new(std::size_t)   = delete;
    static void *operator new[](std::size_t) = delete;
    ~disposal() {
        if (!registry)
            return;
        assert(registry->qb_registry_._disposing == this && "a disposal's frame ended out of its turn: it is a local of the call it frames");
        registry->qb_registry_._disposing = previous;
    }
};

// A using-declaration beside another overload can make the implicit conversion to the registry's
// member pointer fail on MSVC. An explicit cast alone also accepts a replacement declared by the
// server. Compare the types naming the two members instead. They agree only for the same member,
// without evaluating pointer equality (unspecified for a virtual member).
template <typename Server, typename Registry>
inline constexpr bool forwards_disconnection = [] {
    static_assert(qb::detail::complete_class<Server>, "qb::detail::part: a class is asked for its bases where it is complete");
    using signature = void (Registry::*)(std::uint64_t, std::uint64_t);
    using inherited = std::integral_constant<signature, &Registry::disconnected>;
    return !requires { requires std::is_same_v<inherited, std::integral_constant<signature, static_cast<signature>(&Server::disconnected)>>; };
}();
} // namespace detail
} // namespace quic

/**
 * Shared protocol/buffer machinery for I/O surfaces that are not directly backed
 * by one kernel watcher, such as a QUIC stream multiplexed over an UDP endpoint.
 *
 * The derived type owns the actual input/output pipes and must expose:
 *   - in(), out()
 *   - pendingRead(), pendingWrite()
 *   - flush(std::size_t)
 * and, when it has a server to tell of its end: `has_server`, `server()`, `id()` -- `connection_id()` too when its
 * server keys on it. qb's QUIC session (`quic::client`) is such a type: in a class built on it those four are asked
 * of THAT base, whatever the program's class declares under the same names (Huly QB-1284).
 *
 * out() must be a PLAIN buffer -- a pipe the derived type owns: naming it queues nothing. publish() names it for
 * each of its refusals, for its operands and to return it. An output that BEGINS a record when it is named -- a
 * datagram transport's, `transport::udp::out()` -- is outside this contract: a publish that is refused, or whose
 * operand the transport refuses whole, would leave a record with no payload queued, sent as an empty datagram (what
 * `async::io<>::publish()` and `async::output<>::publish()` did until Huly QB-1284; those two name their output once
 * and ask a datagram transport's own append). A datagram object is `async::io<>` or `async::output<>` on
 * `transport::udp`, never this class.
 *
 * This intentionally mirrors the protocol contract of async::io: protocols are
 * owned here and can be switched at runtime. Shipped framers read the stream base's input.
 */
template <typename _Derived>
class buffered_io {
    IProtocol            *_protocol = no_protocol(); // never null: NoProtocol sentinel until switch_protocol()
    detail::protocol_list _protocol_list;            // a clear during a dispatch retires, the dispatch's end destroys (QB-1278)
    bool                  _on_message  = false;
    bool                  _is_disposed = false;
    /// What this class declares since 3.3.0 for qb alone, behind one name: a private name takes part in the name lookup of
    /// a program's session class as any other. `qb_buffered_io_` is reserved for qb.
    struct qb_buffered_io_;
    struct qb_buffered_io_ qb_buffered_io_;
    int                    _reason             = 0;
    int                    _system_error       = 0;
    std::size_t            _max_message_size   = QB_MAX_MESSAGE_SIZE;
    std::size_t            _bytes_read         = 0;
    std::size_t            _bytes_written      = 0;
    std::size_t            _messages_processed = 0;

    template <typename, typename>
    friend class quic::io_handler;

    [[nodiscard]] _Derived &
    derived() noexcept {
        return static_cast<_Derived &>(*this);
    }

    [[nodiscard]] _Derived const &
    derived() const noexcept {
        return static_cast<_Derived const &>(*this);
    }

public:
    using base_io_t = buffered_io<_Derived>;

    buffered_io()                               = default;
    buffered_io(buffered_io const &)            = delete;
    buffered_io &operator=(buffered_io const &) = delete;
    ~buffered_io() noexcept                     = default;

    template <typename _Protocol, typename... _Args>
    _Protocol *
    switch_protocol(_Args &&...args) {
        auto up = std::make_unique<_Protocol>(std::forward<_Args>(args)...);
        if (static_cast<IProtocol &>(*up).ok()) {
            auto *raw = up.get();
            _protocol_list.push_back(std::move(up));
            _protocol = raw;
            return raw;
        }
        return nullptr;
    }

    void
    clear_protocols() {
        // From process_input()'s dispatch, and from under a protocol_pass(), they end once the outermost of those has
        // returned: one may be running under the caller (QB-1278).
        _protocol = no_protocol(); // first: a destructor's switch_protocol() stays the active one; never null
        _protocol_list.clear(_on_message);
    }

    /// Opens a pass, as `io<>::protocol_pass()` does: until the object it returns is destroyed, `clear_protocols()`
    /// retires the protocols instead of destroying them. For code that runs a member function of this component's
    /// protocol outside `process_input()` and from which application code can be reached. Passes nest, with each
    /// other and with `process_input()`'s dispatch. One call's scope: an automatic object of the function that runs
    /// the protocol, never kept, never held across a coroutine's suspension.
    [[nodiscard]] auto
    protocol_pass() noexcept {
        return detail::protocol_list::pass<&buffered_io::_protocol_list, &buffered_io::_on_message, buffered_io>{*this};
    }

    [[nodiscard]] IProtocol *
    protocol() noexcept {
        return _protocol; // never null; "no protocol set" is the NoProtocol sentinel → compare against no_protocol()
    }

    [[nodiscard]] IProtocol const *
    protocol() const noexcept {
        return _protocol; // never null (NoProtocol sentinel when none set)
    }

    [[nodiscard]] bool
    is_connected() const noexcept {
        return !_is_disposed && _reason == 0;
    }

    /// Whether `dispose()` has run: the object has ended and been told so. Its owner hands nothing more over to it
    /// (Huly QB-1283: a QUIC stream session disposed of is neither drained nor reset again).
    [[nodiscard]] bool
    is_disposed() const noexcept {
        return _is_disposed;
    }

    [[nodiscard]] bool
    has_pending_read() const noexcept {
        return _protocol->ok()
               && static_cast<detail::stream_part_t<_Derived> const &>(derived()).pendingRead() > 0; // sentinel ok()==false ⇒ no framed read
    }

    [[nodiscard]] bool
    has_pending_write() const noexcept {
        return static_cast<detail::write_part_t<_Derived> const &>(derived()).pendingWrite() > 0;
    }

    [[nodiscard]] std::size_t
    max_message_size() const noexcept {
        return _max_message_size;
    }

    void
    set_max_message_size(std::size_t size) noexcept {
        _max_message_size = size;
    }

    [[nodiscard]] int
    disconnection_reason() const noexcept {
        return _reason;
    }

    [[nodiscard]] int
    system_error() const noexcept {
        return _system_error;
    }

    [[nodiscard]] std::size_t
    bytes_read() const noexcept {
        return _bytes_read;
    }

    [[nodiscard]] std::size_t
    bytes_written() const noexcept {
        return _bytes_written;
    }

    [[nodiscard]] std::size_t
    messages_processed() const noexcept {
        return _messages_processed;
    }

    void
    close_after_deliver() noexcept {
        // Mark the protocol not-ok so the write path disposes after flushing pending output.
        // Unconditional: NoProtocol::not_ok() is a no-op, so on the shared sentinel this does nothing
        // (it stays immutable / thread-safe) — no `== no_protocol()` guard needed.
        _protocol->not_ok();
    }

    template <typename... _Args>
    auto &
    publish(_Args &&...args) {
        auto &d = static_cast<detail::write_part_t<_Derived> &>(derived());
        if (unlikely(_is_disposed || _reason))
            return d.out();

        const auto max_write = d.max_write_buffer_size();
        if (unlikely(max_write != static_cast<std::size_t>(-1) && d.pendingWrite() >= max_write)) {
            _system_error = 0;
            disconnect(event::disconnect_reason::buffer_overflow);
            return d.out();
        }

        if constexpr (sizeof...(_Args)) {
            const auto before = d.pendingWrite();
            (d.out() << ... << std::forward<_Args>(args));
            const auto after = d.pendingWrite();
            if (unlikely(max_write != static_cast<std::size_t>(-1) && after > max_write)) {
                const auto added    = after - before;
                const auto overflow = after - max_write;
                if constexpr (requires { d.out().free_back(std::size_t{}); }) {
                    if (overflow <= added)
                        d.out().free_back(overflow);
                }
                _system_error = 0;
                disconnect(event::disconnect_reason::buffer_overflow);
            }
        }
        return d.out();
    }

    // Returns the component, not publish()'s raw buffer: every operand of `*this << a << b` passes the
    // write-buffer cap and the disconnection check, as in async::io (Huly QB-292).
    template <typename T>
    _Derived &
    operator<<(T &&data) {
        publish(std::forward<T>(data));
        return derived();
    }

    void
    disconnect(int reason = 1) noexcept {
        _reason = reason ? reason : static_cast<int>(event::disconnect_reason::user_initiated);
    }

    void
    disconnect(event::disconnect_reason reason) noexcept {
        disconnect(static_cast<int>(reason));
    }

    void
    account_read(std::size_t bytes) noexcept {
        _bytes_read += bytes;
    }

    void
    account_written(std::size_t bytes) noexcept {
        _bytes_written += bytes;
    }

    [[nodiscard]] bool
    process_input() noexcept {
        if (unlikely(_is_disposed || _reason))
            return false;
        if (_protocol == no_protocol()) { // no real protocol (NoProtocol sentinel): raw passthrough
            if constexpr (qb::has_on<_Derived, event::pending_read>) {
                const auto pending = static_cast<detail::stream_part_t<_Derived> &>(derived()).pendingRead();
                if (pending) {
                    // A throw ends the object (`handler_error`), answered as the message path answers a reason: the
                    // caller reads the result to dispose of it (Huly QB-1283).
                    if (!detail::run_session_handler(*this, "on(event::pending_read)", [this, pending] {
                            auto evt = event::pending_read{pending};
                            derived().on(std::move(evt));
                        }))
                        return static_cast<detail::write_part_t<_Derived> &>(derived()).pendingWrite() > 0;
                }
            }
            return true;
        }
        if (!_protocol->ok())
            return false;
        if (_on_message)
            return true;

        std::shared_ptr<void> self_guard;
        if constexpr (qb::has_shared_from_this<_Derived> && requires { self_guard = derived().shared_from_this(); }) {
            try {
                self_guard = derived().shared_from_this();
            } catch (std::bad_weak_ptr const &) {
            }
        } else if constexpr (requires { self_guard = derived().shared(); }) {
            // A program can also name an unrelated object shared(). Keep only a pointer to this session or one
            // of its bases, including a shared() inherited from the program's own base.
            using owner_t = std::remove_cvref_t<decltype(derived().shared())>;
            if constexpr (requires { typename owner_t::element_type; }) {
                using element_t = typename owner_t::element_type;
                if constexpr (std::is_void_v<element_t> || std::is_base_of_v<std::remove_cv_t<element_t>, _Derived>) {
                    auto owner = derived().shared();
                    if (owner.get() == static_cast<element_t *>(std::addressof(derived())))
                        self_guard = std::move(owner);
                }
            }
        }

        _on_message     = true;
        std::size_t ret = 0;
        while ((ret = _protocol->getMessageSize()) > 0) {
            const auto frame_exceeds_pending = [&]() noexcept {
                if (!_protocol->should_flush())
                    return false;
                if constexpr (requires { static_cast<detail::stream_part_t<_Derived> &>(derived()).pendingRead(); })
                    return ret > static_cast<detail::stream_part_t<_Derived> &>(derived()).pendingRead();
                else
                    return false;
            }();
            if (unlikely(ret > _max_message_size || frame_exceeds_pending)) {
                _protocol->not_ok();
                _system_error = 0;
                _reason       = -2;
                qb_buffered_io_::end_dispatch(*this);
                return false;
            }

            // Snapshot the protocol pointer AND its should_flush() before onMessage():
            // onMessage() may switch_protocol() or clear_protocols() (retired: destroyed by
            // end_dispatch() once this pass is over, QB-1278). should_flush() is a
            // per-protocol invariant (no setter is ever called), so capturing the OLD
            // protocol's value now is equivalent and removes every post-onMessage deref.
            auto      *protocol         = _protocol;
            const bool old_should_flush = protocol->should_flush();
            // What the handler throws through its protocol is contained here (Huly QB-1283): logged, the reason set
            // (`handler_error`), read just below as a `disconnect()` the handler made.
            try {
                protocol->onMessage(ret);
                ++_messages_processed;
            } catch (...) {
                detail::end_on_handler_exception(*this, "on(message)");
            }

            if (unlikely(_reason)) {
                if (likely(old_should_flush))
                    static_cast<detail::stream_part_t<_Derived> &>(derived()).flush(ret);
                qb_buffered_io_::end_dispatch(*this);
                return static_cast<detail::write_part_t<_Derived> &>(derived()).pendingWrite() > 0;
            }

            // !ok() — or onMessage() dropped the protocol entirely (clear_protocols() → the
            // NoProtocol sentinel, ok()==false). Caught by ok() alone; no per-message null check.
            if (unlikely(!_protocol->ok())) {
                if (likely(old_should_flush))
                    static_cast<detail::stream_part_t<_Derived> &>(derived()).flush(ret);
                if (static_cast<detail::write_part_t<_Derived> &>(derived()).pendingWrite() > 0) {
                    qb_buffered_io_::end_dispatch(*this);
                    return true;
                }
                _system_error = 0;
                _reason       = -1;
                qb_buffered_io_::end_dispatch(*this);
                return false;
            }

            if (likely(old_should_flush))
                static_cast<detail::stream_part_t<_Derived> &>(derived()).flush(ret);
        }
        qb_buffered_io_::end_dispatch(*this);

        if constexpr (qb::has_on<_Derived, event::pending_read> || qb::has_on<_Derived, event::eof>) {
            // A throw ends the object (`handler_error`), answered as the message path answers a reason: the caller
            // reads the result to dispose of it (Huly QB-1283).
            bool       returned = true;
            const auto pending  = static_cast<detail::stream_part_t<_Derived> &>(derived()).pendingRead();
            if (pending) {
                if constexpr (qb::has_on<_Derived, event::pending_read>) {
                    returned = detail::run_session_handler(*this, "on(event::pending_read)", [this, pending] {
                        auto evt = event::pending_read{pending};
                        derived().on(std::move(evt));
                    });
                }
            } else {
                if constexpr (qb::has_on<_Derived, event::eof>) {
                    returned = detail::run_session_handler(*this, "on(event::eof)", [this] {
                        auto evt = event::eof{};
                        derived().on(std::move(evt));
                    });
                }
            }
            if (unlikely(!returned))
                return static_cast<detail::write_part_t<_Derived> &>(derived()).pendingWrite() > 0;
        }
        return _protocol->ok(); // sentinel ok()==false (loop above only runs for a real protocol)
    }

    /// Disposal asks qb's QUIC session (`quic::client`) for `has_server`, `server()`, `connection_id()` and `id()`.
    /// That base declares all four. A member of the program's class answered in qb's place: with a `has_server` of
    /// its own that was false the server was never told and kept the session, with a `connection_id()` or an `id()`
    /// of its own the server was told of another stream, with a `server()` of its own another object was told, or
    /// nothing compiled (Huly QB-1284). A class built on this one directly has no such part and is asked itself.
    /// Past its server's destruction a session ends without a word: one the server held then was disposed of by it, and
    /// this does nothing; one it had let go before is disposed of here, no handler run, nothing of the server read.
    void
    dispose() {
        if (_is_disposed)
            return;
        _is_disposed = true;
        if (qb_buffered_io_::outlived_its_server(*this)) [[unlikely]]
            return;

        if constexpr (qb::has_on<_Derived, event::disconnected>) {
            [[maybe_unused]] const auto frame = qb_buffered_io_::frame_of_its_server(*this); // its handler alone (Huly QB-1284)
            detail::run_teardown_hook("on(event::disconnected)", [this] {
                if (_system_error != 0) {
                    auto evt = event::disconnected::with_error(_reason, _system_error);
                    derived().on(std::move(evt));
                } else {
                    auto evt = event::disconnected{_reason};
                    derived().on(std::move(evt));
                }
            });
        }

        if constexpr (requires { qb::detail::part_t<_Derived, quic::client>::has_server; }) {
            if constexpr (qb::detail::part_t<_Derived, quic::client>::has_server) {
                auto &session = qb::detail::part<quic::client>(derived());
                // The server forgets this object -- not whatever it holds under its ids by then: a reconnected QUIC
                // connector's stream ids start again (Huly QB-1283).
                [[maybe_unused]] const auto frame = qb_buffered_io_::frame_of_its_server(*this); // its server told, alone (Huly QB-1284)
                // Its server's class is asked what 3.3.0 asked of it, its id forms. The form that takes the session is the
                // registry's, called on the registry: a `disconnected()` the class declares that takes a session is the
                // program's own business -- its handlers' way to end a user's --, found by that name in 3.3.0 as now by
                // nothing here, and the session it was told in place of the registry stayed registered for good.
                // Once the registry lets its last sessions go that class is destroyed: the registry forgets the
                // session by its own form -- the two ids, the object that asks named -- and the class is told nothing.
                if constexpr (requires { session.connection_id(); }) {
                    auto &server      = session.server();
                    using server_type = std::remove_reference_t<decltype(server)>;
                    if constexpr (quic::detail::on_qbs_registry<server_type>) {
                        auto &registry      = qb::detail::part<quic::io_handler>(server);
                        using registry_type = std::remove_reference_t<decltype(registry)>;
                        using its_session   = typename registry_type::IOSession;
                        if constexpr (std::is_convertible_v<_Derived *, its_session *>
                                      && !qb_buffered_io_::template hides_the_registrys_form<server_type, registry_type>)
                            registry.disconnected(static_cast<its_session &>(derived())); // an override of the id form still runs
                        else {
                            const auto                            connection = session.connection_id();
                            const auto                            stream     = session.id();
                            quic::detail::disposal<registry_type> caller{registry, std::addressof(derived()), connection, stream};
                            if constexpr (requires { server.disconnected(connection, stream); }) {
                                if (registry.qb_registry_._ending) [[unlikely]]
                                    registry.disconnected(connection, stream); // the registry's own form
                                else
                                    server.disconnected(connection, stream);
                            } else
                                registry.disconnected(connection, stream); // the class hides the id forms and has none
                        }
                    } else
                        server.disconnected(session.connection_id(), session.id());
                } else
                    session.server().disconnected(session.id());
            } else if constexpr (qb::has_on<_Derived, event::dispose>) {
                detail::run_teardown_hook("on(event::dispose)", [this] {
                    auto evt = event::dispose{};
                    derived().on(std::move(evt));
                });
            }
        } else if constexpr (qb::has_on<_Derived, event::dispose>) {
            detail::run_teardown_hook("on(event::dispose)", [this] {
                auto evt = event::dispose{};
                derived().on(std::move(evt));
            });
        }
    }

protected:
    void
    reset_buffered_io_state() noexcept {
        // Not the dispatch flag: it is process_input()'s own, and a handler that resets its component is still
        // under it (Huly QB-1278).
        _is_disposed                    = false;
        qb_buffered_io_._input_returned = false;
        _reason                         = 0;
        _system_error                   = 0;
    }
};

/// What `buffered_io` keeps and asks for qb alone (`buffered_io::qb_buffered_io_`).
template <typename _Derived>
struct buffered_io<_Derived>::qb_buffered_io_ {
    bool _input_returned = false; // QUIC credit claimed by a read or hand-over on disposal

    /// The dispatch is over: the protocols a clear_protocols() retired in it end now, with the dispatch flag still set
    /// (what their destructors saw when the clear destroyed at once -- Huly QB-1278); then the flag clears.
    static void
    end_dispatch(buffered_io &self) noexcept {
        (void) self._protocol_list.end_dispatch<&buffered_io::_protocol_list, &buffered_io::_on_message>(true, self);
        self._on_message = false;
    }

    /// Whether this is a QUIC server's session whose server let it go -- unregistered, its stream closed, its
    /// connection's sessions cleared -- while someone else owned it, and was destroyed since (Huly QB-1284).
    [[nodiscard]] static bool
    outlived_its_server(buffered_io &self) noexcept {
        using session_type = qb::detail::part_t<_Derived, quic::client>;
        if constexpr (requires { requires session_type::has_server; }) {
            using server_type = std::remove_cvref_t<decltype(qb::detail::part<quic::client>(self.derived()).server())>;
            if constexpr (qb::detail::has_part<_Derived, quic::client> && quic::detail::on_qbs_registry<server_type>)
                return qb::detail::part_t<server_type, quic::io_handler>::qb_registry_::outlived(
                    qb::detail::part<quic::client>(self.derived()));
        }
        return false;
    }

    /// No frame: what every session whose server has no endpoint frame gets -- a TCP server's, a client's --, empty and
    /// trivially destructible, so that its dispose is the same instructions as without one.
    struct no_frame {};

    /// A QUIC server's session: its `on(event::disconnected)`, then its server told, each run under a frame of the
    /// server's endpoint (`quic::endpoint::handler_frame`) that ends with it: the endpoint destroyed from that code is
    /// refused as control returns there, before the session or the endpoint is read (Huly QB-1284). Nothing for another.
    /// The endpoint is read from the BASES of the server's class -- qb's QUIC endpoint, for every class derived from
    /// it (`qb::detail::class_part`) --, never from a name looked up in that class, which is the program's: a member type named
    /// `handler_frame` there, public or private, is its own business (it was built in place of the frame, hid the
    /// endpoint's, or did not compile). And the server is the one its session's base has: a `server()` of the program's
    /// own in the session's class answered in its place, and its session's end ran under no frame.
    /// An incomplete server here is refused at compile time. Skipping its frame would leave the handler unguarded.
    [[nodiscard]] static auto
    frame_of_its_server(buffered_io &self) noexcept {
        using session_type = qb::detail::part_t<_Derived, quic::client>;
        if constexpr (
            requires { requires session_type::has_server; }
            && requires(session_type &s) { requires quic::detail::on_qbs_endpoint<std::remove_cvref_t<decltype(s.server())>>; }) {
            auto &endpoint = qb::detail::class_part<quic::endpoint>(qb::detail::part<quic::client>(self.derived()).server());
            return typename std::remove_reference_t<decltype(endpoint)>::handler_frame{endpoint};
        } else
            return no_frame{};
    }

    /// Whether the form of a disposal that takes the session, asked of a server's class, is a member that class
    /// declares, its registry's hidden: the registry's own form is a member of the registry, the class's is not, and a
    /// pointer to a member of a derived class does not convert to one of its base. Nothing of the registry's form is
    /// instantiated by the question. A compiler that refuses the conversion for the registry's form too says yes: the
    /// registry's form by the two ids is then used at its end, with the same result.
    template <typename Server, typename Registry>
    static constexpr bool hides_the_registrys_form =
        !requires(void (Registry::*form)(typename Registry::IOSession &)) { form = &Server::disconnected; };
};

} // namespace qb::io::async

#endif // QB_IO_ASYNC_BUFFERED_IO_H_
