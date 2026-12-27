/**
 * @file qb/io/transport/udp.h
 * @brief UDP datagram transport implementation for the QB IO library.
 *
 * This file provides a transport implementation for UDP sockets,
 * extending the `qb::io::stream` class with UDP-specific functionality including
 * support for datagram-based communication, endpoint identity management (`udp::identity`),
 * and message buffering with destination tracking.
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
 * @ingroup UDP
 */

#ifndef QB_IO_TRANSPORT_UDP_H_
#define QB_IO_TRANSPORT_UDP_H_
#include <array>
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <qb/utility/abi.h> /* QB_ABI_ANCHOR */
#include <qb/utility/branch_hints.h>
#include <qb/utility/functional.h>
#include "../stream.h"
#include "../udp/socket.h"

namespace qb::io::async::detail {
struct write_pass_access; // async/io.h: how the async layer reaches the request a datagram transport keeps for it
struct output_access;     // async/io.h: how its publish() names the output of a component for operands it refused
} // namespace qb::io::async::detail

namespace qb::io::async {
// async/io.h: the two bases that ask a datagram transport what it keeps for its loop alone (`head_writes_on()`).
template <typename _Derived>
class output;
template <typename _Derived>
class io;
} // namespace qb::io::async

namespace qb::io::transport {

/**
 * @class udp
 * @ingroup Transport
 * @brief UDP transport providing connectionless, datagram-based communication.
 *
 * This class implements a transport layer for UDP sockets by extending
 * the generic `qb::io::stream` class, specializing it with `qb::io::udp::socket`.
 * It provides support for identity tracking of remote endpoints, message buffering
 * specific to datagrams, and methods for sending and receiving UDP packets.
 *
 * What a datagram is (Huly QB-1284): what is appended for ONE destination between two SEALS, and
 * it leaves whole or not at all. A seal is every `write()`, whatever it sends or keeps; a `read()` that delivers a
 * datagram -- the answer to it begins a datagram of its own; `setDestination()` to ANOTHER destination (the same one
 * never seals); a `publish_to()` that queues -- a refused one seals nothing --; `close()`; and, for an async object
 * (`async::output<>` / `async::io<>` over this transport), its end, its `start()`, and the beginning and the end of
 * each PUBLISH EXPRESSION: there a datagram is what one expression appends -- `*this << a << b << end;`,
 * `publish(a, b) << c;` -- or one builder held by name during its lifetime, and two statements are two datagrams,
 * whatever the loop does between them (`async::detail::datagram_builder`). An append refused -- past `MaxDatagramSize`
 * or the write-buffer cap -- or whose operand THROWS refuses its WHOLE datagram: everything appended to it since its
 * last seal is removed, and every later append to it is refused (`EMSGSIZE`) until the next seal. The datagrams queued
 * before it are left as they were. Through this transport alone (`out() << x`, no async object) the caller's `write()`
 * is the boundary; on an async object a raw `out()` build is sealed by its next publish expression.
 *
 * A RAW build that is cut leaves its MARK in the queue: a record with no payload, one a build, which `pendingWrite()`
 * counts and nothing ever sends. The `write()` that meets it retires it, counts the build (`dropped_writes()`) and
 * answers `ErrDatagramDropped`. So a caller that writes while something is pending -- `t.out() << m;
 * while (t.pendingWrite()) t.write();`, 3.3's idiom -- reaches the `write()` that seals, and one refused message costs
 * that message alone: with nothing queued for it that loop never wrote, the cut was never sealed, and every later
 * message was refused for the first. An empty queue takes its mark whatever its write-buffer cap; a queue that holds
 * datagrams takes it under the cap only, and past it the build is counted at once. A publish expression of an async
 * object leaves none: what it refuses queues nothing and counts nothing.
 *
 * An operand's PUT -- what writes it into the queue: the pipe's `put`, or a `qb::allocator::pipe<char>::put<T>` of an
 * application's own -- appends to the pipe it is given, and must not touch the transport it is put into, nor the async
 * object over it: no publish to it, no raw `out()` append, no `publish_to()`, no other destination, no `write()`, no
 * read, no `close()` (Huly QB-1284). While the put runs the record has no padding and its sizes are
 * not written yet: a seal made there leaves the append to write them where no record is, a `write()` sends a record
 * that describes no datagram, and an append nested in it releases a padding the record no longer has and counts its
 * own as payload -- on 3.3 and before the same. An operand's EVALUATION may do all of that (it runs before the
 * append: the seal completes what the expression took). A build without NDEBUG asserts the rule WHERE the touch is
 * made (`a_put_runs()`: an assert once the put had returned sees neither a raw append nor a touch a
 * throw followed; the CUT the async object makes for an operand it refuses is a touch too, when the put feeds the
 * builder it is put into) -- what touches nothing passes: the same destination set again, a `publish_to()` the
 * transport refuses, a `read()` that delivers no datagram, a touch of ANOTHER transport --; a release build checks
 * nothing -- a check there costs every append two to eight instructions, counted --, and the misuse is undefined
 * behaviour.
 */
class udp : public stream<io::udp::socket> {
    using base_t = stream<io::udp::socket>;

public:
    udp() = default;
    /// Neither copied nor moved, and said here (Huly QB-1284): the output proxy refers to the transport
    /// it was made in, and the write pass an async object asked of its loop to that object and to its watcher -- a
    /// copy, or what a move left, would write through the other one. The base forbade both already -- its socket is
    /// not copied, and a destructor of its own leaves it no move --: it no longer rests on that.
    udp(udp const &)            = delete;
    udp &operator=(udp const &) = delete;

    /**
     * @brief Indicates that this transport implementation is not secure.
     * @note Declared `static constexpr` for consistency with `transport::tcp`,
     *       `transport::stcp`, `transport::accept` and `transport::saccept`
     *       so that generic code can evaluate `Transport::is_secure()` at
     *       compile time without instantiating an object.
     */
    static constexpr bool
    is_secure() noexcept {
        return false;
    }
    /**
     * @brief Every read is ONE datagram, and a datagram carries whole frames: after the protocol has taken the
     *        complete frames of a datagram, the async component reports what is left (`event::pending_read`) and
     *        DROPS it with the protocol's partial state, so an incomplete frame never becomes the head of the next
     *        datagram's -- another sender's (Huly QB-303; `qb::io::async::detail::resets_input_per_read`).
     */
    static constexpr bool has_reset_on_pending_read = true;

    /**
     * @struct identity
     * @ingroup Transport
     * @brief Identifies a UDP endpoint, extending `qb::io::endpoint` with hashing support.
     *
     * This structure is used to represent the source or destination of a UDP datagram.
     * It inherits from `qb::io::endpoint` and adds a custom hasher for use in
     * unordered collections like `qb::unordered_map`.
     */
    struct identity : public qb::io::endpoint {
        /** @brief Default constructor. */
        identity() = default;

        /**
         * @brief Construct from an existing `qb::io::endpoint`.
         * @param ep The endpoint to copy identity information from.
         */
        identity(qb::io::endpoint const &ep)
            : qb::io::endpoint(ep) {}

        /**
         * @struct hasher
         * @brief Hash function for `udp::identity` objects.
         *
         * This struct provides a hashing operation suitable for using `udp::identity`
         * objects as keys in standard C++ unordered containers.
         * It hashes the raw memory representation of the underlying endpoint data.
         */
        struct hasher {
            /**
             * @brief Hash operator.
             * @param id The `udp::identity` to hash.
             * @return `std::size_t` hash value.
             *
             * @note The `endpoint` base class (`qb::io::endpoint`) always
             *       `zeroset()`s its storage on construction and on every
             *       `as_*()` mutation, so the first `id.len()` bytes cover the
             *       active `sockaddr` union without any uninitialised padding.
             *       Hashing via a `string_view` over these bytes is therefore
             *       deterministic and safe.
             */
            std::size_t
            operator()(const identity &id) const noexcept {
                return std::hash<std::string_view>{}(std::string_view(reinterpret_cast<const char *>(&id), id.len()));
            }
        };

        /**
         * @brief Equality operator.
         *
         * Compares only the meaningful `sockaddr` bytes (first `len()` bytes of
         * the zero-initialised endpoint storage). `memcmp` would behave
         * identically but the `string_view` comparison preserves the existing
         * contract with the hasher above.
         */
        bool
        operator==(identity const &rhs) const noexcept {
            return len() == rhs.len()
                   && std::string_view(reinterpret_cast<const char *>(this), len())
                          == std::string_view(reinterpret_cast<const char *>(&rhs), rhs.len());
        }

        bool
        operator!=(identity const &rhs) const noexcept {
            return !(*this == rhs);
        }
    };

    /**
     * @class ProxyOut
     * @ingroup Transport
     * @brief Proxy class providing a stream-like interface for sending UDP datagrams.
     *
     * This class allows data to be written using `operator<<` and ensures that
     * the data is correctly associated with the current destination `udp::identity`
     * and buffered as a distinct datagram in the UDP transport's output buffer.
     */
    class ProxyOut {
        udp &proxy; /**< Reference to the parent UDP transport instance. */

        /// What became of an operand appended to the datagram under construction (`append()`). An append is refused
        /// for one of three things, and `operator<<` says `EMSGSIZE` for each: the DATAGRAM, which would pass
        /// `MaxDatagramSize` -- that one datagram's refusal, whatever the queue holds --; the QUEUE, which would pass
        /// the write-buffer cap -- whatever the datagram is --; or a datagram CUT since its last seal, to which
        /// nothing more is appended. The async layer's `publish()` reads which
        /// (`async::detail::output_access`, befriended for it): an operand refused for the queue ends the object with
        /// `buffer_overflow`, as a stream object's publish past its cap does (Huly QB-1284: it was dropped
        /// in silence, the object connected, and so was every publish after it); the two others let it go on.
        /// Returned, never kept: nothing of one append is left for the next to read.
        struct appended {
            bool taken;  ///< The operand is in the datagram.
            bool capped; ///< Refused for the write-buffer cap. Otherwise the refusal is the datagram's.
        };

        /// Cuts the datagram under construction -- its record and everything appended to it since its last seal --
        /// unless the append that holds it ends with its operand taken: a refusal returns before `taken` is set, and
        /// a throw (the operand's own `<<`, an allocation of the queue) unwinds through it (Huly QB-1284:
        /// an operand that threw part-way left a record whose sizes no longer described the queue -- an EMPTY
        /// datagram sent, then octets no record described, the object spinning or sending from past the queue).
        /// A RAW build -- `out() << x`, this proxy's own `operator<<` -- leaves a mark where it is cut
        /// (`cut_datagram()`); the async layer's builder, which answers for its expression itself, leaves none. Which
        /// of the two is the guard's TYPE: nothing of it is stored or tested where an operand is taken.
        template <bool Raw>
        struct cut_unless_taken {
            udp &transport;
            bool taken = false;
            ~cut_unless_taken() {
                if (!taken)
                    transport.cut_datagram(Raw);
            }
        };

        /**
         * @brief Appends `data` to the datagram under construction, beginning one when none is: `operator<<`, which
         *        drops what this returns.
         * @return What became of the operand (`appended`). Refused -- `EMSGSIZE` as the system error --, the WHOLE
         *         datagram is removed, as if it had never been begun, and every later append to it is refused until
         *         its next seal (Huly QB-1284: a refused operand left its datagram, which went out without it, and the
         *         operands after it began a datagram that held the suffix alone). An operand that throws cuts it
         *         the same, and the exception is rethrown as it came, the system error untouched. The datagrams
         *         queued before it are left as they were; a refused or thrown FIRST append leaves no record at all,
         *         never an empty datagram to send (Huly QB-304).
         * @tparam Raw The append is a raw build's (`operator<<`): the cut leaves its mark in the queue
         *         (`cut_datagram()`). Not the async builder's, whose expression answers for itself.
         * @pre The operand's put does not touch this transport's datagram (the class's doc): it runs between the
         *      release of the record's padding and the writing of its sizes. A put that publishes to the same object,
         *      changes its destination or calls its `write()` seals or retires the record there, and the sizes below
         *      were written at `begin() + kNoPendingMessage`; one that appends to it
         *      through `out()` has this function entered a second time for the same record. A build without NDEBUG
         *      asserts it where the touch is made -- here at the entry, in each member that seals and in the one that
         *      cuts (`a_put_runs()`) --, and once more after the put for what no member of this
         *      class sees: a queue emptied under the record through the base type. A release build compiles no check.
         */
        template <typename T, bool Raw = false>
        [[nodiscard]] QB_GNU_ALWAYS_INLINE appended
        append(T &&data) {
            assert(!proxy.a_put_runs() && "an operand's put touched the transport it is put into: a raw append through its out()");
            auto                 &owner      = proxy;
            auto                 &out_buffer = static_cast<udp::base_t &>(owner).out();
            cut_unless_taken<Raw> whole{owner}; // a refusal, either one, and a throw cut the whole datagram
            // A saved proxy may have lost its record to a seal or an emptied queue. A cut one takes nothing
            // until the next seal. Only a record we continue has padding to release before the put.
            auto place = owner._last_pushed_offset;
            if (!owner.datagram_begun()) {
                if (place == kRefusedDatagram) {
                    qb::io::socket::set_last_errno(EMSGSIZE);
                    return {false, false};
                }
                place                     = out_buffer.size();
                owner._last_pushed_offset = place;
                out_buffer.template allocate_size<pushed_message>(message_padding_size(0), owner._remote_dest, std::size_t{0},
                                                                  message_storage_size(0));
            } else {
                auto const *p = reinterpret_cast<pushed_message const *>(out_buffer.begin() + place);
                out_buffer.free_back(p->storage_size - sizeof(pushed_message) - p->size);
            }

            {
#ifndef NDEBUG // abi-lint: allow 761c186a1c38 links this transport into the thread's chain of puts for one put: a value Debug asserts read
                const put_in_progress running{proxy}; // this transport is in the chain for the put alone
#endif
                out_buffer << std::forward<T>(data);
            }
            // The put must not have touched the datagram it was put into (the precondition): its record is where it
            // was, and still the one under construction. Every member of this class that touches it asserts that
            // itself, where the touch is made (the cut too); what is left to see here is
            // what none of them sees -- the queue emptied under the record through the base type (`stream<>::close()`,
            // its raw buffer).
            assert(owner._last_pushed_offset == place && owner.datagram_begun()
                   && "an operand's put touched the datagram it is put into: its record is no longer where the append began it");
            // The record is last, with no padding now. Its offset survives even a put that moved the pipe.
            const auto new_payload = out_buffer.size() - place - sizeof(pushed_message);
            const auto new_padding = message_padding_size(new_payload);
            const auto max_write   = owner.max_write_buffer_size();
            const bool too_long    = new_payload > io::udp::socket::MaxDatagramSize;
            if (too_long || out_buffer.size() + new_padding > max_write) {
                // The cap is on what is queued to LEAVE. The marks cut raw builds left before this record are no
                // output -- 3.3.0 queued nothing for a refused build --: an operand that fits without them is taken
                // (a mark took its 128 octets of the cap, and an answer that fitted ended its object). They are
                // counted here alone, where an append is about to be refused, never on the way of one that fits.
                if (too_long || out_buffer.size() + new_padding - owner.marks_before(place) > max_write) {
                    // The datagram's refusal, or else the queue's: the guard cuts the whole datagram, the record a
                    // refused FIRST append began with it -- never kept to leave as an EMPTY datagram (Huly QB-304).
                    qb::io::socket::set_last_errno(EMSGSIZE);
                    return {false, !too_long};
                }
            }

            out_buffer.allocate_back(new_padding); // zero fits even at the end of the allocation
            auto *p         = reinterpret_cast<pushed_message *>(out_buffer.begin() + place);
            p->size         = new_payload;
            p->storage_size = message_storage_size(new_payload);
            whole.taken     = true;
            return {true, false};
        }
        friend struct qb::io::async::detail::output_access;

    public:
        /**
         * @brief Constructor.
         * @param prx Reference to the `udp` transport this proxy will operate on.
         */
        ProxyOut(udp &prx)
            : proxy(prx) {}

        /**
         * @brief Stream output operator to append data to the current datagram being built.
         * @tparam T Type of data to output.
         * @param data Data to send.
         * @return Reference to this `ProxyOut` for chaining.
         * @details Appends data to the current message in the UDP transport's output buffer.
         *          Manages the size tracking for the current datagram being constructed. An append the datagram
         *          cannot take (past `MaxDatagramSize` or the write-buffer cap), or whose operand throws, refuses the
         *          WHOLE datagram: everything appended to it since its last seal is removed -- the queue is left as
         *          it was before the datagram began, never with an empty datagram to send (Huly QB-304) --, and
         *          every later append to it is refused with `EMSGSIZE` until the next seal (`write()`, a `read()`
         *          that delivers, another destination, a `publish_to()` that queues, `close()`: the class's doc). A
         *          throw is rethrown once the datagram is removed. Whatever refused it, nothing else follows from it
         *          here: an async object's own `publish(x)` / `object << x` is what ends the object for the
         *          write-buffer cap.
         *
         *          The build that is cut stays the queue's business until a `write()` meets it: it leaves a MARK
         *          where it was cut -- a record with no payload, which `pendingWrite()` counts and nothing sends --,
         *          so that `out() << m; while (pendingWrite()) write();` still calls `write()`, which retires the
         *          mark, counts the build in `dropped_writes()` and answers `ErrDatagramDropped`: one refused message
         *          costs that message alone (Huly QB-1284: with nothing queued that loop never called `write()`, the
         *          cut was never sealed, and every later message was refused).
         */
        template <typename T>
        auto &
        operator<<(T &&data) {
            static_cast<void>(append<T, true>(std::forward<T>(data)));
            return *this;
        }

        /**
         * @brief Get the total size of data currently pending in the transport's output buffer for writing.
         * @return Number of bytes pending for write across all datagrams in the buffer.
         */
        std::size_t
        size() {
            return static_cast<udp::base_t &>(proxy).pendingWrite();
        }
    };

    /** @brief ProxyOut needs access to private members */
    friend ProxyOut;

private:
#ifndef _WIN32
    /**
     * @struct write_pass_request
     * @brief The write passes an async object of this transport asks of its loop, when the head of its queue writes on
     *        (`head_writes_on()`) and no writability may ever be reported for it (Huly
     *        QB-1284).
     * @details The async layer's own (`qb::io::async::detail::write_pass`: a watcher of the object's loop), kept by the
     *          transport so that an object over a stream transport carries nothing of it, and released with the
     *          transport: nothing of it outlives the object. Not for applications.
     */
    struct write_pass_request {
        virtual ~write_pass_request() = default;
        /// One write pass at the loop's next iteration, once however often it is asked. An iteration as any other:
        /// under a core's cadence it polls the backend or not as that cadence says, and what was asked is served
        /// either way.
        virtual void ask() noexcept = 0;
        /// The head was kept for a would-block: it is tried again later -- 1 ms after it was first kept, the wait
        /// doubled each time it is kept again, 50 ms at most --, unless a pass is asked sooner (`ask()`).
        virtual void ask_later() noexcept = 0;
        /// `ask()` for a pass that HOLDS the reads of the object that asks -- its pass ended on its budget, and what
        /// it left is written before it reads again --: the fire calls `reads_again(reader)` first, which watches
        /// readability again, then makes the pass. The reads come back at the loop's next iteration whatever the
        /// system reports of the socket and whatever the queue has become.
        virtual void ask_holding(bool (*reads_again)(void *) noexcept, void *reader) noexcept = 0;
        /// What was asked is dropped: the object stops, or ends.
        virtual void withdraw() noexcept = 0;
    };
#endif

    ProxyOut         _out{*this};         /**< Output proxy for stream-like sending. */
    udp::identity    _remote_source;      /**< Source `udp::identity` of the last datagram delivered. */
    udp::identity    _remote_dest;        /**< Destination `udp::identity` for outgoing datagrams when using the `_out` proxy. */
    qb::io::endpoint _datagram_source;    /**< What a read's `recvfrom` names: the source once its datagram is delivered. */
    std::size_t      _dropped_reads  = 0; /**< Datagrams taken off the socket and dropped (`dropped_reads()`). */
    std::size_t      _dropped_writes = 0; /**< Datagrams a write retired, refused for themselves (`dropped_writes()`). */
#ifndef _WIN32
    std::unique_ptr<write_pass_request> _write_pass; /**< The async layer's request (`write_pass_request`), made at its first need. */
    /// How many times in a row the async layer armed a later try for the head of the queue (`ask_later()`): what
    /// doubles its wait. The head's own: zero again as soon as a datagram leaves the queue, sent or dropped.
    std::uint8_t _head_tries = 0;
    friend struct qb::io::async::detail::write_pass_access;
#endif
    // `head_writes_on()` is the loop's question, asked by the two async bases over a datagram transport and by what
    // makes their write passes: no member a program's own name can meet (it was public, and a program's own
    // `head_writes_on()`, called bare in a class built on this one, became this one in silence).
    template <typename _Derived>
    friend class qb::io::async::output;
    template <typename _Derived>
    friend class qb::io::async::io;

    /**
     * @struct pushed_message
     * @brief Internal structure representing a datagram message in the output buffer.
     * @private
     *
     * @note UDP is a datagram protocol: `sendto(2)` either transmits the whole
     *       datagram or fails — partial sends do not exist. The previous
     *       implementation carried an `offset` field that modelled partial
     *       sends (inherited from TCP stream logic) and could loop forever on
     *       `EMSGSIZE`. That field has been removed; a single `write()` call
     *       either consumes the whole datagram or reports the error to the
     *       caller.
     */
    struct pushed_message {
        udp::identity ident;            /**< Destination identity. */
        std::size_t   size         = 0; /**< Size of the payload (excluding this header). */
        std::size_t   storage_size = 0; /**< Header + payload + alignment padding. */
    };

    static constexpr std::size_t
    align_message_storage(std::size_t const size) noexcept {
        constexpr auto alignment = alignof(pushed_message);
        return ((size + alignment - 1u) / alignment) * alignment;
    }

    static constexpr std::size_t
    message_storage_size(std::size_t const payload_size) noexcept {
        return align_message_storage(sizeof(pushed_message) + payload_size);
    }

    static constexpr std::size_t
    message_padding_size(std::size_t const payload_size) noexcept {
        return message_storage_size(payload_size) - sizeof(pushed_message) - payload_size;
    }

    /**
     * @brief Sentinel offset meaning "no datagram currently under construction".
     *
     * When `_last_pushed_offset == kNoPendingMessage` a subsequent call to
     * `out()` (stream-style append) will allocate a fresh `pushed_message`
     * header and start a new datagram. Otherwise the value is the byte offset
     * of the current in-progress `pushed_message` inside `_out_buffer`. Every seal stores it (the class's doc).
     */
    static constexpr std::size_t kNoPendingMessage = (std::numeric_limits<std::size_t>::max)();

    /// The place of a datagram CUT since its last seal -- an append refused, or whose operand threw (Huly QB-1284):
    /// every later append to it is refused, and `out()` begins no record for it, until a seal stores
    /// `kNoPendingMessage`. Past any queue's size, as that one is: `datagram_begun()` reads false for it, and it is
    /// tested only where a datagram is begun -- an append that continues one tests nothing more.
    static constexpr std::size_t kRefusedDatagram = kNoPendingMessage - 1u;

    /// The `size` of a record that is no datagram: the MARK a raw build leaves in the queue where it was cut
    /// (`cut_datagram()`). No datagram has that size -- `write()` refuses any past `MaxDatagramSize` --, and an
    /// EMPTY one, which `out()` alone queues and `write()` sends, has 0.
    static constexpr std::size_t kCutDatagram = (std::numeric_limits<std::size_t>::max)();

    std::size_t _last_pushed_offset = kNoPendingMessage;

    /// One link of the chain of the transports whose operand PUT is running on this thread (Huly QB-1284):
    /// an append keeps one on its stack around the put, in a build without NDEBUG (`ProxyOut::append()`), and every
    /// member that touches a transport's datagram asserts its transport is in no link (`a_put_runs()`) -- the append at
    /// its entry, each seal, and the cut (`cut_datagram()`) --: the touch is named where it is made, a
    /// raw `out()` append and a touch that a throw follows included, which an assert after the put never saw.
    /// A CHAIN, not one transport: a put into A that publishes to B, whose own put
    /// touches A, is stopped too. Defined in every build mode, and its two members the same in each -- a program whose
    /// translation units disagree on NDEBUG keeps ONE constructor and ONE destructor of it, whichever unit's, and they
    /// pair --; only its use is under `#ifndef NDEBUG`: a release build makes no link and compiles nothing of it.
    struct put_in_progress {
        udp const             *transport;
        put_in_progress const *outer;

        explicit put_in_progress(udp const &into) noexcept
            : transport(&into)
            , outer(_puts) {
            _puts = this;
        }
        put_in_progress(put_in_progress const &)            = delete;
        put_in_progress &operator=(put_in_progress const &) = delete;
        ~put_in_progress() {
            _puts = outer;
        }
    };
    /// The chain's innermost link, or null: a data member, `inline` and `QB_ABI_ANCHOR` as qb's other thread-locals in
    /// headers are -- one a thread across the shared images of a program (`scripts/check-cross-compiler-statics.sh`:
    /// never a function's local static) --, kept OUTSIDE the transport's object, whose layout NDEBUG leaves alone
    /// (`scripts/check-abi-macro-split.py`), as the builder's table of passes is. Constant-initialized, trivially
    /// destructible, and READ under `#ifndef NDEBUG` alone.
    QB_ABI_ANCHOR static inline thread_local put_in_progress const *_puts = nullptr;

    /// Whether an operand's put into THIS transport is running on this thread: what each touch of the datagram asserts
    /// is false, in a build without NDEBUG -- nothing else calls it, and a release build compiles nothing of it.
    [[nodiscard]] bool
    a_put_runs() const noexcept {
        for (auto const *link = _puts; link != nullptr; link = link->outer) {
            if (link->transport == this)
                return true;
        }
        return false;
    }

    /// Whether a datagram is under construction: its place is remembered AND a record fits there in the queue. The
    /// second half is what holds when the queue was emptied by something that knows nothing of that place -- the
    /// base's `close()` or its raw buffer, reached through `stream<io::udp::socket>`, and this class's own `close()`:
    /// the place outlived the queue, and the next append took what lay there in the emptied buffer for its record
    /// (Huly QB-1284). It never reads false for a datagram that is under construction: its record is
    /// the LAST of the queue -- begun at the queue's end, grown by the proxy alone, and its place forgotten by whatever
    /// queues behind it (`publish_to()`) or retires a datagram before it (`write()`, a seal) --, so it lies whole inside
    /// the queue. `kNoPendingMessage` is past any queue's size: one test covers it. Against the test of the sentinel
    /// it replaces (measured: callgrind, g++ 14 -O3): one instruction more for an `out()` that begins a datagram, six
    /// for `out() << x`, fourteen when that goes on with a datagram begun -- `out()` and the append each test it.
    [[nodiscard]] bool
    datagram_begun() const noexcept {
        const std::size_t queued = _out_buffer.size();
        return _last_pushed_offset <= queued && queued - _last_pushed_offset >= sizeof(pushed_message);
    }

    /// Cuts the datagram under construction (Huly QB-1284): its record and everything appended to it since
    /// its last seal go -- it is the last of the queue (above), so the queue is left as it was before it began, the
    /// datagrams before it untouched -- and its place reads `kRefusedDatagram` until the next seal. Out of line: the
    /// path of a refusal or of a throw.
    ///
    /// Never while an operand's put into THIS transport runs, and a build without NDEBUG asserts it, as every member
    /// that touches the record does. The async layer's builder cuts for an operand its
    /// admission refuses -- the object has ended, the queue is at its cap --, and a put that feeds the builder it is
    /// being put into reached this from under the append that runs it: the record freed, and the program stopped only
    /// after the put, with another assert's words -- or not at all when the put then threw. The cuts that are no touch
    /// are made outside any put into this transport: the append's own guard once the put's link is gone (a refusal, a
    /// put that threw), the builder's end by unwinding, the raw build a handler left when it threw, and a cut made
    /// inside a put for an append to ANOTHER transport.
    ///
    /// A RAW build (`leaves_a_mark`: the proxy's own `operator<<`) leaves a MARK where it is cut, once, however many
    /// of its operands are refused after that: a record of no payload whose size reads `kCutDatagram`. The mark is
    /// what keeps the cut the queue's business -- `pendingWrite()` counts it, so the caller that writes while
    /// something is pending calls `write()`, which retires it, counts the build (`dropped_writes()`) and answers
    /// `ErrDatagramDropped`; it sends nothing, and the seal that `write()` is ends the refusals (Huly QB-1284: a
    /// build cut on an empty queue left nothing, `while (pendingWrite()) write();` never ran, and every later message
    /// was appended to the cut one and refused, for ever). An empty queue always takes its mark, whatever the
    /// write-buffer cap -- that is the queue with nothing else to call `write()` for --; a queue that holds something
    /// takes it under the cap only, and the build that finds no room, or no memory, is counted here instead: the marks
    /// are bounded as the datagrams are. The async layer's cuts leave none: its builder answers for its own
    /// expression, which queues nothing and counts nothing when it is refused.
    QB_NOINLINE QB_COLD void
    cut_datagram(bool const leaves_a_mark = false) noexcept {
        assert(!a_put_runs() && "an operand's put touched the transport it is put into: a cut by its async object");
        const bool cut_before = _last_pushed_offset == kRefusedDatagram; // its mark is queued, or it is the builder's
        if (datagram_begun()) {
            _out_buffer.free_back(_out_buffer.size() - _last_pushed_offset);
            if (!_out_buffer.size())
                _out_buffer.reset();
        }
        _last_pushed_offset = kRefusedDatagram;
        if (!leaves_a_mark || cut_before)
            return;
        const auto queued    = _out_buffer.size();
        const auto max_write = this->max_write_buffer_size();
        if (!queued || max_write == static_cast<std::size_t>(-1) || queued + message_storage_size(0) <= max_write) {
            try {
                auto &mark        = _out_buffer.allocate_size<pushed_message>(message_padding_size(0));
                mark.ident        = _remote_dest;
                mark.size         = kCutDatagram;
                mark.storage_size = message_storage_size(0);
                return;
            } catch (...) { // no memory for a mark: counted below
            }
        }
        ++_dropped_writes;
    }

    /// Seals the datagram under construction: it stays queued, complete, and the next append begins another; a cut
    /// one is refused no more. For the async layer: the end and the start of an object, the beginning and the end of
    /// each publish expression (`async::detail::output_access`, `async::detail::datagram_builder`).
    void
    seal_datagram() noexcept {
        assert(!a_put_runs() && "an operand's put touched the transport it is put into: a seal by its async object, as a publish to it");
        _last_pushed_offset = kNoPendingMessage;
    }

    /// Where the datagram under construction lies in the queue -- `kNoPendingMessage` once sealed, `kRefusedDatagram`
    /// once cut. For the async layer's builder, which keeps the place its last take went to: another place when it
    /// appends again, is cut or unwinds tells that a seal not its own completed what it took (Huly QB-1284).
    [[nodiscard]] std::size_t
    datagram_place() const noexcept {
        return _last_pushed_offset;
    }

    /// Whether the record `out()` would begin passes the write-buffer cap: `out()` begins none there, and the async
    /// layer's `publish()` with no operand ends its object for it, as for a queue at its cap (Huly QB-1284: the
    /// record was begun up to one header past the cap, and what was appended to it refused in silence).
    [[nodiscard]] bool
    begins_past_the_cap() const noexcept {
        // No cap is the largest size, which no queue passes: one comparison for the two.
        return !datagram_begun() && _last_pushed_offset != kRefusedDatagram
               && _out_buffer.size() + message_storage_size(0) > this->max_write_buffer_size() && begins_past_it();
    }

    /// The output proxy as it stands: what `out()` returns, less the datagram `out()` begins when none is pending -- an
    /// append through the proxy begins one itself. For the async layer's datagram builder, which appends its operands
    /// to it and names no `out()` for an operand it refuses -- an object that has ended or is ending, a queue at its
    /// cap -- (`async::detail::output_access`): the record `out()` began there stayed queued with no payload, and left
    /// as an empty datagram -- in the dispatch that ended the object, or when it was started again (Huly
    /// QB-1284).
    [[nodiscard]] ProxyOut &
    out_as_it_stands() noexcept {
        return _out;
    }
    friend struct qb::io::async::detail::output_access;

    /// What a read takes: one octet past the largest UDP payload, so that a longer datagram -- an AF_UNIX one, or an IPv6
    /// jumbogram, which recvfrom truncates to the buffer on POSIX -- reads that octet too and is told apart (Huly QB-1284).
    static constexpr std::size_t kReadSize = io::udp::socket::MaxReceivedDatagramSize + 1u;

    /// What a read reports of ONE datagram, never of the socket: on Windows, one longer than the buffer (WSAEMSGSIZE:
    /// truncated and gone) and the ICMP reports of an earlier send -- a port unreachable (WSAECONNRESET) and a time to
    /// live expired (WSAENETRESET), which `udp::socket` turns off but a socket made elsewhere may still deliver. POSIX
    /// reports an earlier send's ICMP only on a CONNECTED socket -- one converted from an `io::socket`: a port
    /// unreachable (ECONNREFUSED), a host or network unreachable or down, a path's MTU (EMSGSIZE), and the other hard
    /// reports Linux delivers there -- a protocol unreachable (ENOPROTOOPT), a host isolated (ENONET), a parameter
    /// problem (EPROTO); over IPv6, a destination administratively prohibited, a policy's or a reject route's refusal
    /// (EACCES) --; the read that answers it consumes it (Huly QB-1284: these four ended the object).
    /// EACCES is also what a security module answers EVERY read with, which no read consumes:
    /// `refused_for_every_read()` tells the two apart. ENAMETOOLONG is `socket::recvfrom()`'s own answer: a datagram
    /// whose sender no endpoint holds, taken off the socket. Not IP_RECVERR's: its reports stay on the
    /// error queue, which only its owner drains (MSG_ERRQUEUE), and readiness would come back for ever. A connected
    /// AF_UNIX socket whose peer closed: macOS reads ECONNRESET and the object ends -- under kqueue at its next
    /// dispatch, no readability reported --; Linux reads nothing: its next send tells.
    [[nodiscard]] static constexpr bool
    a_datagrams_own_read_error(int error) noexcept {
#ifdef _WIN32
        return error == WSAEMSGSIZE || error == WSAECONNRESET || error == WSAENETRESET;
#else
#ifdef ENONET
        if (error == ENONET) // Linux's alone
            return true;
#endif
        return error == ECONNREFUSED || error == EHOSTUNREACH || error == ENETUNREACH || error == EHOSTDOWN || error == ENETDOWN
               || error == EMSGSIZE || error == ENOPROTOOPT || error == EPROTO || error == EACCES || error == ENAMETOOLONG;
#endif
    }

    /// What a send refuses for ONE datagram, never for the socket: its size; its destination -- unreachable, down, an
    /// address this socket cannot use or of another family, refused by a policy (broadcast, a firewall), an AF_UNIX
    /// peer that shut its receiving side --; the network it goes through; an ICMP report of an earlier datagram. That
    /// datagram is dropped as a network drops one, and the queue goes on (Huly QB-1284: one unreachable peer ended the
    /// object that serves every peer). A failure of the socket itself -- closed (EBADF, WSAENOTSOCK), out of memory,
    /// shut down for sending (EPIPE, WSAESHUTDOWN) -- is none; `a_datagrams_own_refusal()` says where one of these
    /// errnos is a datagram's after all, or the socket's for good.
    [[nodiscard]] static constexpr bool
    a_datagrams_own_send_error(int error) noexcept {
#ifdef _WIN32
        // WSAEINVAL is not one: sendto() reports it for its flags. WSAEFAULT is: a destination shorter than this socket's
        // family (an IPv4 one on an IPv6 socket), the buffer being the queue's. No destination, on an unconnected socket:
        // WSAENOTCONN, WSAEDESTADDRREQ or WSAEFAULT (MSDN names all three; which one, unmeasured) -- each listed.
        switch (error) {
            case WSAEMSGSIZE:
            case WSAEHOSTUNREACH:
            case WSAENETUNREACH:
            case WSAEHOSTDOWN:
            case WSAEADDRNOTAVAIL:
            case WSAEAFNOSUPPORT:
            case WSAEDESTADDRREQ:
            case WSAEACCES:
            case WSAEFAULT:
            case WSAECONNRESET:
            case WSAENETRESET:
            case WSAENOTCONN:
            case WSAENAMETOOLONG: // a Unix path that does not fit sun_path (`endpoint::as_un()`)
                return true;
            default:
                return false;
        }
#else
        // EINVAL is one: with this transport's flags, sendto() reports it for the destination (a length or a family
        // this socket does not take, a port 0). EPERM is a firewall's refusal (netfilter). An AF_UNIX destination that
        // is gone answers ENOENT (its path removed) or ECONNREFUSED (no socket bound there any more; on IP, an ICMP
        // report), ENOTDIR, ELOOP, ENAMETOOLONG and EPROTOTYPE one that never was a datagram socket's -- the peer that
        // sent the last datagram exited, say -- and ENOTCONN or EDESTADDRREQ no destination at all (an AF_UNIX sender
        // that bound nothing, a reply target never set). EISCONN: a destination other than its peer named to a
        // connected socket of macOS or a BSD (`udp::socket::write()` sends one named to that peer unnamed).
        // ENOPROTOOPT, EPROTO and ENONET: the hard ICMP reports of an earlier datagram that Linux delivers to a
        // connected socket, met by its next send as its next read would meet them. A would-block and
        // ENOBUFS are not one -- the socket's own buffer, or an allocation, retried -- but for an AF_UNIX destination
        // whose queue is full: `refused_by_an_af_unix_destination()`.
        switch (error) {
            case EMSGSIZE:
            case EHOSTUNREACH:
            case ENETUNREACH:
            case EHOSTDOWN:
            case ENETDOWN:
            case EADDRNOTAVAIL:
            case EAFNOSUPPORT:
            case EINVAL:
            case EDESTADDRREQ:
            case EACCES:
            case EPERM:
            case ECONNREFUSED:
            case ENOENT:
            case ENOTDIR:
            case ELOOP:
            case ENAMETOOLONG:
            case EPROTOTYPE:
            case ENOTCONN:
            case EISCONN:
            case ENOPROTOOPT:
            case EPROTO:
#ifdef ENONET
            case ENONET: // Linux's alone
#endif
                return true;
            default:
                return false;
        }
#endif
    }

    /// Whether the send of the datagram at the head of the queue, refused with `error`, was refused for that ONE
    /// datagram -- dropped and counted, the queue going on -- and not for the socket: the object ends then (Huly
    /// QB-1284). `a_datagrams_own_send_error()` decides, but in three places, each
    /// where an errno is the socket's for good on one shape and a datagram's on another:
    /// - EPIPE (WSAESHUTDOWN) is the socket shut down for sending, which nothing lifts: the object ends, as in 3.3,
    ///   connected or not -- everywhere but one place. On Linux an AF_UNIX DESTINATION that shut its receiving side
    ///   answers it too (measured, Linux 7.0): a datagram NAMED to another socket than the peer this one is
    ///   connected to -- or by an unconnected socket -- is that destination's, dropped (`names_its_peer()`).
    /// - EINVAL, on macOS: an AF_UNIX peer that shut its receiving side answers it to every send that reaches it, and
    ///   nothing else measured gives a send that reaches the peer EINVAL (a size answers EMSGSIZE, a full peer
    ///   ENOBUFS, the socket's own shutdown EPIPE, a peer gone ECONNRESET then EDESTADDRREQ): a send with no
    ///   destination on an AF_UNIX socket, or one named to its peer (sent to it unnamed: `udp::socket::write()`),
    ///   ends the object, as Linux's EPIPE does. A named one stays the destination's -- an address this socket cannot
    ///   use answers EINVAL too.
    /// - ECONNREFUSED, on Linux: the AF_UNIX peer the socket is connected to, gone, ends the object
    ///   at its next send to it, named or not, as 3.3.0 did -- a new socket bound at its path is not the peer
    ///   (`refused_by_its_peer_gone()`). Any other socket's is one datagram's: an IP peer's ICMP report, a destination
    ///   named that is gone, a reply target never set.
    /// The socket is asked about its peer on those refusals alone, and the error is left as the refusing send set it.
    [[nodiscard]] bool
    a_datagrams_own_refusal(pushed_message const &msg, int const error) noexcept {
#ifdef _WIN32
        static_cast<void>(msg);
        return a_datagrams_own_send_error(error); // WSAESHUTDOWN is none: the socket shut down for sending, for good
#else
        if (error == EPIPE) [[unlikely]] {
#if defined(__linux__)
            if (msg.ident.len() != 0 && msg.ident.af() == AF_UNIX) {
                const bool its_peer = transport().names_its_peer(msg.ident);
                qb::io::socket::set_last_errno(error);
                return !its_peer;
            }
#endif
            return false;
        }
        if (!a_datagrams_own_send_error(error))
            return false;
#if defined(__linux__)
        if (error == ECONNREFUSED) [[unlikely]]
            return !refused_by_its_peer_gone(msg);
#endif
#if defined(__APPLE__)
        if (error == EINVAL) [[unlikely]] {
            const bool its_peer = msg.ident.len() == 0 ? transport().address_family() == AF_UNIX
                                                       : msg.ident.af() == AF_UNIX && transport().names_its_peer(msg.ident);
            qb::io::socket::set_last_errno(error);
            return !its_peer;
        }
#endif
        return true;
#endif
    }

#if defined(__linux__)
    /// Whether a send refused ECONNREFUSED on Linux was refused by the AF_UNIX peer this socket is connected to, gone --
    /// the object ends, told -- and not for one datagram (Huly QB-1284).
    /// Out of line and cold: asked on that refusal alone; the last error left as it was.
    /// THROUGH THE ASSOCIATION -- a send with no destination, or one named to the peer, which `udp::socket::write()`
    /// sends unnamed, a name the peer took after the adoption learned before it sends (`write()`) --, an AF_UNIX's
    /// ECONNREFUSED comes from its connected peer alone, dead (measured, Linux 7.0: the kernel disconnects the socket
    /// there; an unconnected one answers ENOTCONN): the object ends at that send, whatever the peer -- named, a socket
    /// pair's end, one connected behind the object. A datagram named to another destination is that destination's:
    /// a failed lookup of a name, ECONNREFUSED or ENOENT, is no peer's end (Huly QB-1284: it was taken for its
    /// peer's, and a live peer whose path was unlinked ended the object). An IP socket's ECONNREFUSED is an ICMP
    /// report of an earlier datagram: one datagram's. Every later send through a socket the kernel disconnected would
    /// answer ENOTCONN -- one datagram's, for a reply target never set --: the object's end closes that socket
    /// (`async::io`'s teardown: a socket refused for good is closed whoever ended the object).
    QB_NOINLINE QB_COLD bool
    refused_by_its_peer_gone(pushed_message const &msg) noexcept {
        auto      &own  = transport();
        const bool gone = (msg.ident.len() == 0 || own.is_its_peer(msg.ident)) && own.address_family() == AF_UNIX;
        qb::io::socket::set_last_errno(ECONNREFUSED);
        return gone;
    }
#endif

#ifndef _WIN32
    /// The send of the head, refused with what a CONNECTED IP socket answers for an EARLIER send -- an ICMP port
    /// unreachable (ECONNREFUSED), a host or network unreachable or down, a path's MTU, the other hard reports
    /// (`a_datagrams_own_read_error()`): the system delivers such a report to the socket's next call, a send as well as
    /// a read, and that call consumes it and sends nothing. The report is the earlier datagram's -- written, returned
    /// as written, and lost --; the head was refused nothing, and ONE more send carries it (Huly QB-1284: the head was
    /// retired for it, so a peer back on its port lost the first datagram written to it). The report is counted, in
    /// `dropped_writes()`: one datagram of this socket was dropped, the earlier one.
    ///
    /// One more send and no other, so nothing spins for a peer gone for good: each send there is answered by the
    /// report of the one before, and sent once more -- two sends a datagram and the getpeername() that tells a
    /// connected IP socket (on macOS a NAMED destination pays its EISCONN retry at both: five calls), one count each.
    /// Refused again for itself (its own size, a destination no route reaches: the same errno, twice), the head is
    /// dropped, as before, and counted once; refused for itself by ANOTHER errno, the first refusal was a report
    /// indeed and the head is a second datagram dropped, counted too (macOS answers a pending report before it looks
    /// at what is sent: a peer gone, then a head past `net.inet.udp.maxdgram`, are ECONNREFUSED then EMSGSIZE -- one
    /// count for the two before); refused for the socket -- its buffer full --, it is kept as any head is, the report
    /// counted. Two reports in a row with one errno -- a second one arriving between the two sends -- cannot be told
    /// from the head's own refusal asked twice: counted once, the head dropped.
    /// A socket that is not connected gets no report: what it answers is the head's own, dropped as before, and the
    /// question costs it one getpeername(). Nor an AF_UNIX one, whose ECONNREFUSED is its peer gone, now.
    QB_NOINLINE QB_COLD int
    written_past_a_late_report(pushed_message const &msg, char const *payload) noexcept {
        const int         refused = qb::io::socket::get_last_errno();
        const auto        peer    = transport().peer_endpoint();
        const bool        reports = peer.len() != 0 && peer.af() != AF_UNIX;
        const int         again   = reports ? transport().write(payload, msg.size, msg.ident) : -1;
        const std::size_t storage = msg.storage_size;
        if (!reports)
            qb::io::socket::set_last_errno(refused); // getpeername() moved it: the refusal reported is the send's
        ++_dropped_writes;
        if (again >= 0) {
            retire_head(storage); // the head has left; what is counted is the earlier datagram
            return again;
        }
        if (!reports || a_datagrams_own_refusal(msg, qb::io::socket::get_last_errno())) {
            // Refused for itself by ANOTHER errno than the first refusal's: that one was an earlier datagram's report
            // indeed, and the head is a second datagram dropped -- two counts. The same errno twice is one refusal of
            // the head asked twice: one count, as before.
            if (reports && qb::io::socket::get_last_errno() != refused)
                ++_dropped_writes;
            retire_head(storage);
            return ErrDatagramDropped;
        }
        return again; // the socket's own refusal: the head is kept
    }
#endif

    /// A datagram read whole, of `size` octets (already in the input buffer): its sender becomes the source and the reply
    /// target, and the datagram under construction is sealed -- the answer to this one begins a datagram of its own,
    /// never appended to one begun before the read, even for the same peer (Huly QB-1284: a head kept for
    /// a would-block was never retired, and the next answer to the same peer went into the previous answer's record).
    int
    delivered(int size) noexcept {
        assert(!a_put_runs() && "an operand's put touched the transport it is put into: a read that delivered a datagram");
        static_cast<qb::io::endpoint &>(_remote_source) = _datagram_source;
        setDestination(_remote_source);
        _last_pushed_offset = kNoPendingMessage;
        return size;
    }

    /// EACCES on a read is one of two things that only a second read tells apart: a connected socket's report of an
    /// earlier send (Linux, over IPv6: a destination administratively prohibited, a policy's or a reject route's
    /// refusal), which the read that answered it consumed; or a security module's refusal of every read, which no read
    /// consumes -- dropped as a report, the socket stayed readable and the loop came back for ever. One peek that does
    /// not wait tells: refused again, the error is the socket's, and the object ends as it did before; anything else --
    /// a datagram, a read that would block -- and the report is gone. A second EACCES report met by the
    /// peek is told apart by nothing: the object ends. Another report of the read list the peek met -- Linux hands a
    /// pending one to any read, a peek's too, before its queue -- was consumed by it: dropped, and counted.
    /// XNU's peek leaves a pending report where it is (soreceive() clears so_error only for a read that is no
    /// peek: read in its source, not measured): a report the peek met there would be met again by the next read, and
    /// counted twice. Reaching it takes a read that XNU answers EACCES first, of which none is known.
    /// The system error is left at EACCES either way.
#ifdef _WIN32
    [[nodiscard]] static constexpr bool
    refused_for_every_read() noexcept {
        return false;
    }
#else
    QB_NOINLINE QB_COLD bool
    refused_for_every_read() noexcept {
        if (qb::io::socket::get_last_errno() != EACCES)
            return false;
        char      octet;
        const int peeked = qb::io::socket::recv(transport().native_handle(), &octet, 1, MSG_PEEK | MSG_DONTWAIT);
        const int error  = peeked < 0 ? qb::io::socket::get_last_errno() : 0;
        if (peeked < 0 && error != EACCES && a_datagrams_own_read_error(error))
            ++_dropped_reads; // a second report, the peek's
        qb::io::socket::set_last_errno(EACCES);
        return peeked < 0 && error == EACCES;
    }
#endif

    /// A read that delivers nothing: a datagram longer than what the read keeps -- the largest UDP payload, or the room
    /// under the cap --, taken off the socket and dropped; or what the system reported, a datagram's own error dropped
    /// with it. Neither the source nor the reply target moves.
    QB_NOINLINE QB_COLD int
    not_delivered(int ret) noexcept {
#ifdef _WIN32
        // An UNBOUND socket's recvfrom() answers WSAEINVAL ("the socket has not been bound", MSDN): nothing can have
        // arrived where no address is, and its first send binds it. A would-block, as POSIX answers it: a client read
        // before its first send -- a restart under a pending disconnect(), a kill -- ended with 10022 (by reading). MSDN's
        // other causes are none of this read's: an unknown flag, or MSG_OOB on a socket with SO_OOBINLINE enabled -- it
        // passes no flag, MSG_NOSIGNAL being 0 there --; a length of zero or less, on a byte-stream socket only. Nor can
        // the would-block spin: wepoll asks AFD for readability as data received (AFD_POLL_RECEIVE) or a disconnect,
        // neither of which a socket with no address gets -- by reading wepoll, not AFD --; a dispatch the loop FEEDS
        // comes once.
        if (ret < 0 && qb::io::socket::get_last_errno() == WSAEINVAL) {
            qb::io::socket::set_last_errno(WSAEWOULDBLOCK);
            return ret;
        }
#endif
        if (ret >= 0)
            qb::io::socket::set_last_errno(EMSGSIZE);
        else if (!a_datagrams_own_read_error(qb::io::socket::get_last_errno()) || refused_for_every_read())
            return ret;
        ++_dropped_reads;
        return ErrDatagramDropped;
    }

    /// A read whose datagram goes through the stack: the input buffer takes it only once its length is known, @p room
    /// octets at most. A longer one is dropped, and so is one there is no memory to keep, as a network drops one: the
    /// peers of an object are not lost for it, and a datagram left on the socket would call the loop back for ever.
    QB_NOINLINE int
    read_apart(std::size_t const room) noexcept {
        std::array<char, kReadSize> datagram;
        const auto                  ret = transport().read(datagram.data(), datagram.size(), _datagram_source);
        if (static_cast<std::size_t>(ret) > room) // an error casts past it
            return not_delivered(ret);
        if (ret > 0) {
            char *kept = nullptr;
            try {
                kept = _in_buffer.allocate_back(static_cast<std::size_t>(ret));
            } catch (...) { // told below: the exception's end may write the thread's error (Huly QB-1364)
            }
            if (kept == nullptr) {
                qb::io::socket::set_last_errno(qb::io::socket_error_no_memory);
                ++_dropped_reads;
                return ErrDatagramDropped;
            }
            std::memcpy(kept, datagram.data(), static_cast<std::size_t>(ret));
        }
        return delivered(ret);
    }

    /// Room for one datagram read whole at the end of the input buffer; null when there is no memory for it.
    [[nodiscard]] char *
    room_for_a_datagram() noexcept {
        try {
            return _in_buffer.allocate_back(kReadSize);
        } catch (...) {
            return nullptr;
        }
    }

    /// Retires the datagram at the head of the queue, sent or dropped. Only the cursor moves: this never relocates the
    /// datagrams queued behind it -- see write(). For `write()` and what it calls alone: the datagram under
    /// construction is sealed there, on entry, and nothing is said of it again here (3.3.0 sealed once a datagram, at
    /// this place; a second store here was two instructions more a datagram sent).
    void
    retire_head(std::size_t storage_size) noexcept {
        assert(_last_pushed_offset == kNoPendingMessage && "a datagram is retired by write() alone, which seals first");
        _out_buffer.free_front(storage_size);
        if (!_out_buffer.size())
            _out_buffer.reset();
#ifndef _WIN32
        _head_tries = 0; // another datagram is the head: its later tries begin at the first wait
#endif
    }

#ifndef _WIN32
    /// Whether the refusal of the send just made for `msg`, the head of the queue, may be the full queue of an AF_UNIX
    /// destination -- the one test `write()` pays inline for a refused send; what it opens is out of line.
    [[nodiscard]] bool
    refusal_may_be_an_af_unix_destinations(pushed_message const &msg) const noexcept {
#if defined(__linux__)
        // A destination NAMED. A datagram with none goes to the peer the socket is connected to, and is kept whatever
        // refused it -- the socket's own buffer, or that peer's full queue, for which the kernel registered the wake
        // on that very send --: at once, no system call (asking the socket's name and what is
        // charged to it at every refused send with no destination would change nothing).
        return msg.ident.len() != 0 && msg.ident.af() == AF_UNIX;
#else
        // XNU and the BSDs answer a full destination ENOBUFS, the one answer that decides there. The peer a datagram
        // with no destination goes to is an AF_UNIX destination too: its family is asked of the system for
        // that answer alone, never for another refusal.
        if (qb::io::socket::get_last_errno() != ENOBUFS)
            return false;
        return msg.ident.len() != 0 ? msg.ident.af() == AF_UNIX : transport().address_family() == AF_UNIX;
#endif
    }

    /// A send refused for the datagram at the head of the queue that may be the refusal of an AF_UNIX destination whose
    /// queue is full -- a peer that does not read --, that destination's alone (Huly QB-1284): retried,
    /// it came back at once, for ever, and every datagram queued behind it waited.
    ///
    /// Linux answers three things with a would-block: a full destination; this socket's own buffer full -- what its
    /// peers have not read stays charged to it --; and the peer the socket is connected to, full, whose reads the
    /// kernel wakes it for. Whose refusal it was is told by the kernel's own answer to ONE more send, made at once
    /// (`udp::socket::write_again()`): never by the socket's writability -- reported only under a quarter of its buffer
    /// charged while its sends succeed up to the whole --, nor by one reading of what is charged to it
    /// (Huly QB-1284: a receiver that read one datagram between the refusal and the reading turned the socket's own
    /// buffer into a destination's queue, and a datagram for a peer that reads was dropped). Taken, the datagram has
    /// left after all: retired, its octets returned as any write's. Refused again for a destination that is not the
    /// connected peer, it is that destination's queue: dropped. Anything else is kept, `-1` and the system error of
    /// the send that refused it: this socket's own buffer or its connected peer, waited for (a would-block); a refusal
    /// of that second send for the datagram itself -- a peer gone meanwhile -- is dropped as `write()` drops one, and
    /// the socket's own failure ends the object as any. `ENOBUFS` is an allocation there: kept, nothing sent again.
    /// The answer is exact for a socket nothing else sends on (`write_again()`'s premise: a descriptor duplicated or
    /// inherited that sends between the two may turn this socket's own buffer into a drop), and the second send never
    /// waits, whatever the socket's mode.
    ///
    /// XNU and the BSDs answer a full destination `ENOBUFS`, the connected peer's too -- measured on macOS, whose write
    /// filter reports the socket writable while every send is refused: a wait would spin a core --: dropped.
    ///
    /// A dropped datagram is retired and counted, the system error left the refusing send's. A full queue is a full
    /// queue: a peer that reads slower than it is written to loses what its queue cannot take -- Linux holds
    /// net.unix.max_dgram_qlen + 1 datagrams at a socket not connected to the sender, macOS 4096 octets --, as a UDP
    /// peer does, where the retry waited for it at a full core.
    QB_NOINLINE QB_COLD int
    refused_by_an_af_unix_destination(pushed_message const &msg, char const *payload, int ret) noexcept {
#if defined(__linux__)
        const int error = qb::io::socket::get_last_errno();
        if (error != EAGAIN && error != EWOULDBLOCK)
            return ret;
        bool its_destination = false;
        ret                  = transport().write_again(payload, msg.size, msg.ident, its_destination);
        if (ret >= 0) {
            retire_head(msg.storage_size);
            return ret;
        }
        if (!its_destination && !a_datagrams_own_refusal(msg, qb::io::socket::get_last_errno()))
            return ret;
#else
        static_cast<void>(payload);
        static_cast<void>(ret);
#endif
        retire_head(msg.storage_size);
        ++_dropped_writes;
        return ErrDatagramDropped;
    }

    /// Whether a write of the head, kept for a would-block, may be taken now: asked by the later try of that head
    /// (`write_pass_request::ask_later()`) before it writes. On Linux, whether the socket's own buffer has room -- with
    /// none the send is refused whatever its destination, and the try is put off without a write: two system calls.
    /// With room the write is made, and its own answer tells: one system call for a datagram that leaves, five for
    /// one that the peer the socket is connected to still refuses (`udp::socket::write_again()`). Elsewhere a
    /// would-block is the socket's own buffer, which nothing reads for it: the write itself is the test.
    [[nodiscard]] bool
    kept_head_may_leave() const noexcept {
#if defined(__linux__)
        return transport().send_buffer_has_room();
#else
        return true;
#endif
    }
#endif

public:
    /**
     * @brief How many datagrams the reads of this transport took off the socket and dropped -- longer than what a read
     *        keeps, reported by the system for themselves (`ErrDatagramDropped`), or refused by the protocol of the async
     *        object that reads them (Huly QB-1381) -- since it was made.
     * @details A drop is silent by design: UDP is lossy, and an object that serves every peer goes on. The count is what
     *          tells it -- a rising one is a peer or a path to look at (Huly QB-1284). Read it on the thread that drives
     *          the transport, as any of its state.
     */
    [[nodiscard]] std::size_t
    dropped_reads() const noexcept {
        return _dropped_reads;
    }

    /**
     * @brief How many queued datagrams the system refused for themselves -- their size, their destination, the network
     *        they go through -- and `write()` retired without sending, since this transport was made.
     * @details An `event::eos` says the queue is empty: each datagram sent, or dropped and counted here. A count that
     *          rises with every send is a socket-wide refusal (a firewall, a network down) the object does not end for
     *          (Huly QB-1284). Read it on the thread that drives the transport.
     *
     *          A RAW build the transport refused (`out() << x` past `MaxDatagramSize` or the write-buffer cap) is
     *          counted here too, once: when `write()` retires its mark, or at the refusal when the queue had no room
     *          for a mark.
     *          So is, on POSIX, the report of an EARLIER send that a send on a socket connected over IP met: the
     *          datagram that met it is sent once more and may well leave, what is counted is the earlier one.
     *          On macOS a datagram longer than the socket's send buffer is refused at its send and counted here, as
     *          any the system refuses for itself (`udp::socket::MaxDatagramSize`).
     */
    [[nodiscard]] std::size_t
    dropped_writes() const noexcept {
        return _dropped_writes;
    }

private:
    /**
     * @brief Whether the datagram at the head of the queue is named to an AF_UNIX destination: the async layer then
     *        writes without waiting for the socket's writability (Huly QB-1284).
     * @details Linux reports an AF_UNIX datagram socket writable only under a quarter of its send buffer charged --
     *          what its peers have not read yet stays charged to it --, while its sends succeed up to the whole: a
     *          writability that a peer that does not read withholds would never come, and the datagrams queued for the
     *          others waited for it. So such a head waits for no writability: a pass writes on, 64 datagrams at most
     *          -- as it does whatever the destination (`async::detail::write_on()`) --, and a pass is asked of the loop
     *          at its next iteration (`write_pass_request`) for what a pass left under its budget and for what is
     *          published outside one -- `publish()`, `ready_to_write()`, `start()`: a datagram queued from a timer or
     *          another object's handler waited for the object's next read.
     *
     *          A pass that ends on such a head KEPT for a would-block -- on Linux the socket's own buffer full, or the
     *          peer it is connected to -- asks for no pass at the next iteration, which would come back at every one.
     *          The head is tried again when a writability is reported, at the object's next read or publication, and
     *          otherwise LATER, at a bounded rate: 1 ms after it was kept, the wait doubled each time it is kept
     *          again, 50 ms at most -- twenty tries a second for as long as it stays kept and nothing is published
     *          --, and from 1 ms again for the next head once a datagram has left the queue. A publication made
     *          outside the dispatch of a message -- `publish(x)` that queues something, `ready_to_write()` -- is
     *          not held to that rate, by design: it asks for a pass at the loop's next iteration, which tries the kept
     *          head at once -- on Linux three system calls while the socket's own buffer is still full (the refused
     *          send, and the two readings that tell whose refusal it was), five when it is the peer the socket is
     *          connected to that refuses it again --, and the later tries go on from the wait they had reached. An
     *          object that publishes at every iteration while its head stays kept pays that at every iteration; a
     *          publish the transport refuses whole, or that an operand's throw cut, asks for nothing (Huly QB-1284:
     *          a throw out of an operand's put asked). No writability comes past a quarter of the buffer,
     *          and it is under that quarter too that Linux wakes the sender its connected peer refused: with more than
     *          a quarter held by a peer that does not read, the peers that filled the rest could read all of it and
     *          nothing tried the head again -- for ever, for an object that only writes. A peer that
     *          reads is now served within those 50 ms. On Linux a later try reads first what is charged to the socket,
     *          and writes nothing while its buffer is still full: two system calls a try, twenty tries a second at
     *          most; with room it writes -- one more for a datagram that leaves, five more for one that the peer the
     *          socket is connected to still refuses (`udp::socket::write_again()`). Elsewhere the write is the try.
     *
     *          False for a datagram with NO destination, which goes to the peer the socket is connected to: telling
     *          an AF_UNIX socket from another there would cost a system call a pass, so what a pass leaves of it
     *          waits for a writability, as a stream's, and is never tried later. That wait ends, for a peer that reads, when
     *          everything charged to the socket is that peer's: Linux reports the socket writable, and wakes it, once
     *          the peer has read down to a quarter of the buffer. It may not end when the socket also sends to other
     *          sockets, by name: what one of those leaves unread past a quarter of the buffer withholds that
     *          writability, and a datagram with no destination that a send REFUSED then waits for that socket to
     *          read, or for the object's next read, which a refusal never suspends -- name the peer, and the head
     *          writes on. What a pass leaves on its BUDGET waits for neither: the object's own next pass writes it
     *          (`io<>::write_before_the_next_read()`). False on Windows and for every other family: what a
     *          refusal keeps there waits for a writability.
     */
    [[nodiscard]] bool
    head_writes_on() const noexcept {
#ifndef _WIN32
        if (!_out_buffer.size())
            return false;
        auto const &msg = *reinterpret_cast<pushed_message const *>(_out_buffer.begin());
        return msg.ident.af() == AF_UNIX && msg.ident.len() != 0;
#else
        return false;
#endif
    }

public:
    /**
     * @brief Get the source `udp::identity` (endpoint) of the last successfully received datagram.
     * @return Constant reference to the source `udp::identity`.
     * @note This is updated by the `read()` method upon successful reception of a datagram -- never by a read that
     *       delivers none: a datagram dropped, a read that would block (Huly QB-1284).
     */
    const udp::identity &
    getSource() const noexcept {
        return _remote_source;
    }

    /**
     * @brief Set the destination `udp::identity` for subsequent outgoing datagrams sent via `out()` or `operator<<`.
     * @param to The `udp::identity` of the remote endpoint to send to.
     * @details If the destination changes from the previously set one, the datagram under construction is sealed: a
     *          new datagram header (`pushed_message`) will be created in the output buffer upon the next write
     *          operation via `out()`. The SAME destination seals nothing -- called between two appends, they are one
     *          datagram; and a datagram cut since its last seal stays refused (Huly QB-1284: an empty queue
     *          sealed it too, so the operands after a refused one that had emptied the queue began a datagram of
     *          their own). A datagram is what is appended for one destination between two seals: the class's doc.
     */
    void
    setDestination(udp::identity const &to) noexcept {
        if (to != _remote_dest) {
            assert(!a_put_runs() && "an operand's put touched the transport it is put into: another destination");
            _remote_dest        = to;
            _last_pushed_offset = kNoPendingMessage;
        }
    }

    /**
     * @brief Get the output proxy (`ProxyOut`) for stream-like sending to the current destination.
     * @return Reference to the `ProxyOut` instance.
     * @details If no datagram is currently being constructed for the current `_remote_dest`,
     *          this method initializes a new `pushed_message` header in the output buffer.
     *          Subsequent writes via the returned proxy will append to this datagram. It begins none, and sets
     *          `EMSGSIZE`, for a datagram cut since its last seal -- every append to it is refused until then -- nor
     *          past the write-buffer cap: no bare record is ever queued, to leave as an empty datagram (Huly
     *          QB-1284).
     * @note What `out() << x` appends is ONE datagram until the next seal (the class's doc). Through this transport
     *       alone, the caller's `write()` is the boundary: a datagram cut is sealed by the next `write()` -- which
     *       also sends the head of the queue, if one is queued --, by `close()`, a `publish_to()` that queues or
     *       another destination; setting the same destination again seals nothing. On an async object a raw build asks
     *       NOTHING of the loop, as `publish_to()`: the publish expression that finds it OPEN seals it and asks the
     *       loop to write it, whatever becomes of its own datagram; sealed by something else first -- a read
     *       that delivers, another destination, a `publish_to()`, the object's end or its `start()` --, it leaves with
     *       the next write pass: built by the handler of a message, with that dispatch's write half; anywhere else,
     *       call `ready_to_write()` (an expression after it that is refused whole, or unwinds, asks nothing).
     *       A handler that throws with one open has it cut in `on(message)` alone
     *       (`drop_datagram_on_handler_exception()`), and any other handler's leaves at its next seal. Build a datagram
     *       through ONE API: a raw build and the publish expression after it are two datagrams (Huly
     *       QB-1284).
     */
    auto &
    out() {
        if (!datagram_begun()) {
            if (_last_pushed_offset == kRefusedDatagram || begins_past_the_cap()) {
                qb::io::socket::set_last_errno(EMSGSIZE);
                return _out;
            }
            _last_pushed_offset = _out_buffer.size();
            auto &m             = _out_buffer.allocate_size<pushed_message>(message_padding_size(0));
            m.ident             = _remote_dest;
            m.size              = 0;
            m.storage_size      = message_storage_size(0);
        }

        return _out;
    }

    /**
     * @brief Read a single datagram from the UDP socket.
     * @return Number of bytes read on success (size of the datagram); 0 for a datagram of no octets, whose sender
     *         still becomes the reply target. `ErrDatagramDropped` for a datagram taken off the socket and dropped
     *         (below): the socket goes on, read again. Another negative value on error (what `recvfrom` answered) -- a
     *         read that would block included, told apart by the system error, as for any socket.
     * @details Reads a datagram into the internal input buffer (`_in_buffer`).
     *          Upon successful read, `_remote_source` is updated with the sender's endpoint,
     *          and `setDestination(_remote_source)` is called to set this as the default reply-to target. A read that
     *          delivers a datagram seals the datagram under construction: the answer to it begins one of its own,
     *          even to the same peer (Huly QB-1284).
     *          A read takes any UDP datagram whole: up to `io::udp::socket::MaxReceivedDatagramSize` octets, an IPv6
     *          datagram's largest payload (Huly QB-1284: it took 65507, IPv4's, so an IPv6 datagram past them was
     *          truncated on Linux and macOS and refused on Windows, where that refusal ended the UDP object).
     * @note A datagram is kept whole or not at all, and the input buffer never grows past `max_read_buffer_size()`. A
     *       datagram the read cannot keep is taken off the socket and dropped, the read answering `ErrDatagramDropped`:
     *       one longer than the largest UDP payload -- only an AF_UNIX datagram or an IPv6 jumbogram can be -- or than
     *       the room left under the cap (`EMSGSIZE` as the system error), and what the system reports of one datagram: on
     *       Windows `WSAEMSGSIZE` and the ICMP reports `WSAECONNRESET` / `WSAENETRESET` of an earlier send, on POSIX a
     *       connected socket's reports of an earlier send (`ECONNREFUSED`, unreachable, down, a path's `EMSGSIZE`, a
     *       protocol unreachable, a parameter problem, an administrative refusal -- `EACCES`, unless a second read is
     *       refused the same: a security module's refusal of every read is the socket's) and a datagram whose sender's
     *       address no endpoint holds (`ENAMETOOLONG`: an AF_UNIX path past `sun_path`, which XNU binds) -- and one there
     *       is no memory to keep (`ENOMEM`, `WSAENOBUFS` on Windows). Neither the source nor the reply target moves for
     *       it. With the buffer already past a cap set under it, the read is refused before the socket is touched:
     *       `ErrBufferLimitExceeded`.
     */
    [[nodiscard]] int
    read() noexcept {
        if (this->_max_read_buffer_size < _in_buffer.size())
            return ErrBufferLimitExceeded;

        const auto remaining = this->_max_read_buffer_size - _in_buffer.size();
        if (remaining < kReadSize)
            return read_apart(remaining);
        char *const room = room_for_a_datagram();
        if (room == nullptr) [[unlikely]]
            return read_apart(kReadSize - 1u);
        const auto ret = transport().read(room, kReadSize, _datagram_source);
        if (qb::likely(static_cast<std::size_t>(ret) < kReadSize)) { // a datagram read whole; an error casts past it
            _in_buffer.free_back(kReadSize - static_cast<std::size_t>(ret));
            return delivered(ret);
        }
        _in_buffer.free_back(kReadSize);
        return not_delivered(ret);
    }

    /**
     * @brief Write the next complete datagram from the output buffer to its destination.
     * @return Number of bytes successfully written on success.
     *         Returns 0 if the output buffer is empty.
     *         Returns `ErrDatagramDropped` when the system refused that datagram for itself (below), or when the head
     *         is the mark of a raw build that was cut (the class's doc): it is retired, and the next one is written by
     *         the next call.
     *         Returns another negative value on error (e.g., from `socket::sendto`), the datagram kept.
     * @details UDP is a datagram protocol: `sendto(2)` either transmits the whole
     *          datagram or fails. There is no such thing as a partial send, so this
     *          method always either consumes the whole `pushed_message` on success or
     *          propagates the error code to the caller: a transient one (`not_send_error()`) is retried by the async
     *          layer, any other ends the object (`event::disconnected` with that system error).
     *
     *          A refusal of ONE datagram is not the socket's: its size, its destination -- unreachable, down, an address
     *          this socket cannot use or of another family, refused by a policy, an AF_UNIX peer that shut its receiving
     *          side --, the network it goes through. That datagram is retired and
     *          dropped, as a network drops one, and the queue goes on (Huly QB-1284: one unreachable peer ended the
     *          object that serves every peer). On POSIX a refusal of that kind answered to a socket CONNECTED over IP
     *          may be the report of an EARLIER send -- a port unreachable for a datagram already gone, which the system
     *          hands to the next call and clears --: the datagram at the head is sent once more in the same call
     *          (`written_past_a_late_report()`). It leaves when nothing refuses it, its octets returned; it is retired
     *          and dropped when that send is refused for it too; it is kept when the socket itself refuses. The report
     *          is counted (`dropped_writes()`) once, whatever follows, and a peer gone for good costs one call a
     *          datagram. A socket that is not connected pays one `getpeername()` at such a refusal. Not on Windows,
     *          whose reports come at a read. A socket shut down for sending (EPIPE, WSAESHUTDOWN) ends the object, as
     *          in 3.3 -- but on Linux for a datagram named to an AF_UNIX destination other than the socket's peer, which
     *          answers EPIPE when it shut its receiving side: dropped --, and so do, on macOS, an AF_UNIX peer that shut
     *          its receiving side (EINVAL) and, on Linux, a peer gone (ECONNREFUSED through the association): see
     *          `a_datagrams_own_refusal()`.
     *
     *          So is, on POSIX, a datagram to an AF_UNIX destination whose queue is full -- a peer that does not read:
     *          the send came back at once, for ever, and every datagram queued behind it waited. Linux answers it with
     *          a would-block, as it answers this socket's own buffer full and the peer it is connected to: one more
     *          send, made at once, tells whose refusal it was (`udp::socket::write_again()`) -- taken, the datagram has
     *          left and its octets are returned; refused again for a destination that is not that peer, it is retired,
     *          dropped and counted. XNU and the BSDs answer a full destination `ENOBUFS` -- named, or the peer the
     *          socket is connected to, which a datagram with no destination goes to --: dropped and counted the same.
     *          The system error is left the refusing send's. This socket's own buffer full, and on Linux the peer it is
     *          connected to -- named, or with no destination: kept at once --, are waited for, as any transient error:
     *          that datagram is kept. A peer that reads, but slower than it is written to, loses what its queue cannot
     *          take, as a UDP peer does -- Linux holds `net.unix.max_dgram_qlen` + 1 datagrams at a socket not
     *          connected to the sender, 11 by default, macOS 4096 octets: the transport no longer waits for it.
     *
     *          What its peers have not read stays charged to this socket. Once that fills its send buffer, every send
     *          is refused and the datagram kept, without spinning -- and what is published meanwhile queues, up to
     *          `max_write_buffer_size()`: the datagram the queue has no room for is refused there, WHOLE --
     *          `publish_to()` and `out() << x` answer `EMSGSIZE`, the queue as it was before that datagram began --,
     *          and an async object's own `publish(x)` / `object << x` ends the object for it with `buffer_overflow`,
     *          as it does for a queue already at the cap (the cap is the queue's: a stream object ends the same; a
     *          datagram past `MaxDatagramSize` is refused whole too, and the object goes on). From a quarter of that
     *          buffer Linux reports the socket unwritable while its sends still succeed, and wakes it only once its
     *          peers have read down to that quarter: a head named to an AF_UNIX destination is written without waiting
     *          for a writability
     *          (`head_writes_on()`) -- 64 datagrams a pass at most, as any --, and one that was kept is tried again by the async
     *          object at a bounded rate -- 1 ms later, doubled to 50 ms at most --, so it leaves within 50 ms of the
     *          room its peers make, however little they read. A caller that drives `write()` itself calls it again.
     *
     *          A datagram whose size would exceed `io::udp::socket::MaxDatagramSize`
     *          is rejected (the whole datagram is removed and `EMSGSIZE` is reported by
     *          the `ProxyOut`), not clamped — clamping would silently truncate the
     *          message. Callers that need to send bigger payloads must fragment at
     *          the application level.
     *
     *          Every call seals the datagram under construction, whatever it sends or keeps: what is appended after
     *          it begins a datagram of its own -- a head kept for a would-block no longer takes the appends that
     *          follow -- and a datagram cut since its last seal is refused no more (Huly QB-1284).
     *
     *          Inlined at each call, the write pass's first: g++ spends one inlining budget a translation unit, and a
     *          unit that grows elsewhere leaves this call out of line -- a call and its frame for every datagram
     *          written, for a change in another class (the commit has the figures).
     */
    QB_GNU_ALWAYS_INLINE int
    write() noexcept {
        assert(!a_put_runs() && "an operand's put touched the transport it is put into: a write() of it");
        _last_pushed_offset = kNoPendingMessage; // a seal (the class's doc)
        // Every queued datagram occupies a whole multiple of `alignof(pushed_message)`, so the
        // buffer offsets that address a header — `begin()` below, after any number of
        // `free_front(storage_size)` calls have retired earlier datagrams, and
        // `begin() + _last_pushed_offset` in the ProxyOut append path — stay correctly aligned
        // for their `reinterpret_cast<pushed_message *>`. That is what lets this function retire
        // a datagram by advancing the cursor instead of compacting the queue behind it.
        static_assert(message_storage_size(0) % alignof(pushed_message) == 0 && message_storage_size(1) % alignof(pushed_message) == 0
                          && message_storage_size(alignof(pushed_message) - 1u) % alignof(pushed_message) == 0,
                      "pushed_message storage must be a whole multiple of its alignment");

        if (!_out_buffer.size())
            return 0;

        auto &msg   = *reinterpret_cast<pushed_message *>(_out_buffer.begin());
        auto *begin = _out_buffer.begin() + sizeof(pushed_message);

        if (qb::unlikely(msg.size > io::udp::socket::MaxDatagramSize))
            return no_datagram_at_the_head(msg);

#if defined(__linux__)
        // A name the AF_UNIX peer took after the adoption, learned here -- the object's, on its thread -- and not in the
        // socket's const `write()`, which reads it alone: a datagram named to it then goes
        // through the association (`udp::socket::write()`). Nothing for any other socket.
        if (transport().connected_to_an_unnamed_peer() && msg.ident.af() == AF_UNIX) [[unlikely]]
            transport().learn_peer_name();
#endif
        const auto ret = transport().write(begin, msg.size, msg.ident);

        if (qb::likely(ret >= 0)) {
            // UDP is all-or-nothing: the whole pushed_message is consumed on success.
            // Only the cursor moves — this call never relocates the datagrams still queued
            // behind it. `write()` sends exactly one datagram per call, so compacting here
            // would memmove the whole remaining queue once per queued datagram: draining a
            // burst of K datagrams would cost O(K x bytes) instead of O(bytes). What this
            // retires is reclaimed by the next append, on the pipe's own terms
            // (`allocate_back()` compacts once the retired front passes half the capacity
            // and grows otherwise, so the queue settles at ~4x the bytes in flight). The
            // static_assert on message_storage_size guarantees the advanced cursor stays
            // aligned for the next header's reinterpret_cast.
            retire_head(msg.storage_size);
            // Report the number of bytes the kernel actually accepted so the async
            // layer can keep accurate write-throughput statistics.
            return ret;
        }
        return refused_at_its_send(msg, begin, ret);
    }

private:
    /// `write()` found no datagram to send at the head: the mark of a raw build that was cut (`cut_datagram()`), of
    /// which nothing is sent -- retired and counted here, where the caller reads it; the seal `write()` made is what
    /// lets the next build begin --, or a record past `MaxDatagramSize`, which no append leaves: refused, kept. Out of
    /// line, with what a refused send asks (`refused_at_its_send()`): what `write()` keeps inline is a datagram that
    /// leaves, so that it is inlined where it is called, as it was in 3.3.0 (Huly QB-1284).
    QB_NOINLINE QB_COLD int
    no_datagram_at_the_head(pushed_message const &msg) noexcept {
        qb::io::socket::set_last_errno(EMSGSIZE);
        if (msg.size != kCutDatagram)
            return -1;
        retire_head(msg.storage_size);
        ++_dropped_writes;
        return ErrDatagramDropped;
    }

    /// The octets the marks of cut raw builds take in the queue before the record at `end`: nothing of theirs leaves,
    /// and the write cap is on what does (`ProxyOut::append()`). A walk of the queue's records, made where an append is
    /// about to be refused for the cap and nowhere else.
    [[nodiscard]] QB_NOINLINE QB_COLD auto
    marks_before(std::size_t const end) const noexcept -> std::size_t {
        std::size_t marks = 0;
        for (std::size_t at = 0; at < end;) {
            auto const &record = *reinterpret_cast<pushed_message const *>(_out_buffer.begin() + at);
            if (record.size == kCutDatagram)
                marks += record.storage_size;
            at += record.storage_size;
        }
        return marks;
    }

    /// Whether `more` octets pass the write-buffer cap `max_write` behind what is queued to LEAVE, the marks of cut raw
    /// builds aside (`marks_before()`). Asked where the whole queue passes it, by the readers of the cap that put no
    /// operand: `out()` and `publish()` with none (`begins_past_the_cap()`), `publish_to()`, the async layer's admission.
    [[nodiscard]] QB_NOINLINE QB_COLD bool
    passes_the_cap(std::size_t const more, std::size_t const max_write) const noexcept {
        const auto queued = _out_buffer.size();
        return queued - marks_before(queued) + more > max_write;
    }

    /// `begins_past_the_cap()` of a queue that passes it with its marks.
    [[nodiscard]] QB_NOINLINE QB_COLD bool
    begins_past_it() const noexcept {
        return passes_the_cap(message_storage_size(0), this->max_write_buffer_size());
    }

    /// The send of the head was refused: whose refusal it is, and what becomes of the head (`write()`'s doc).
    QB_NOINLINE QB_COLD int
    refused_at_its_send(pushed_message const &msg, [[maybe_unused]] char const *begin, int ret) noexcept {
        if (a_datagrams_own_refusal(msg, qb::io::socket::get_last_errno())) [[unlikely]] {
#ifndef _WIN32
            // A connected IP socket's report of an EARLIER send refused this one, which nothing refuses: sent again.
            if (a_datagrams_own_read_error(qb::io::socket::get_last_errno()))
                return written_past_a_late_report(msg, begin);
#endif
            retire_head(msg.storage_size); // that datagram's refusal, not the socket's: dropped, the queue goes on
            ++_dropped_writes;
            return ErrDatagramDropped;
        }
#ifndef _WIN32
        // A would-block or an ENOBUFS answered for an AF_UNIX destination that does not read is that datagram's too --
        // named, or the peer the socket is connected to, which an empty destination sends to (on macOS that
        // peer's ENOBUFS was kept as the socket's own, and retried at every writability XNU reports while it refuses
        // every send -- a core spun until the peer read).
        if (refusal_may_be_an_af_unix_destinations(msg))
            return refused_by_an_af_unix_destination(msg, begin, ret);
#endif
        return ret;
    }

public:
    /**
     * @brief Publish (enqueue) data to be sent to the current default destination (`_remote_dest`).
     * @param data Pointer to the data to publish.
     * @param size Size of the data in bytes.
     * @return Pointer to the copied data within the output buffer.
     * @details This is a convenience method that calls `publish_to(_remote_dest, data, size)`: the data is queued as
     *          a datagram of its own -- one datagram a call --, never appended to the one being built. On an async
     *          object it asks nothing of the object's loop, as `publish_to()` does. In a class that brings its async
     *          base's `publish` into its scope -- `async::udp::server` and `client` do -- this one is
     *          spelled `qb::io::transport::udp::publish(data, size)`, from `qb::` -- the name before a `::` is looked
     *          up among namespaces and types alone, and a class of an application's is outside `qb::io`:
     *          `transport::udp` names this class only where `qb::io` is in scope, inside it or behind a `using
     *          namespace qb::io;` --: unqualified, the pair is refused at compile time.
     */
    char *
    publish(char const *data, std::size_t size) noexcept {
        return publish_to(_remote_dest, data, size);
    }

    /**
     * @brief Publish (enqueue) data to be sent to a specific `udp::identity` destination.
     * @param to The destination `udp::identity` (endpoint).
     * @param data Pointer to the data to publish.
     * @param size Size of the data in bytes.
     * @return Pointer to the copied data within the output buffer.
     * @details Adds the data as a new datagram in the `_out_buffer`, targeting the specified `to` endpoint.
     *          A `pushed_message` header is prepended to manage this datagram. One that queues is a seal: the datagram
     *          under construction is complete, and the next append begins another. One that is refused -- past
     *          `MaxDatagramSize` or the write-buffer cap: `nullptr`, `EMSGSIZE`; no memory for it: `nullptr`, `ENOMEM`
     *          (`WSAENOBUFS` on Windows) -- seals nothing (Huly QB-1284).
     * @note On an async object (`async::output<>` / `async::io<>` over this transport) it asks NOTHING of the
     *       object's loop -- a member of the transport, it knows none --, as before 3.4: what it queues leaves with the
     *       next write pass. Called by the handler of a message, that is the write half of its dispatch, which sends
     *       EVERY datagram the handler queued -- 64 a pass at most, what is left written before the next read
     *       (Huly QB-1284: all but the first waited for the object's next read). Anywhere else -- a timer,
     *       another object's handler, an object that only writes -- call `ready_to_write()` after it: an expression
     *       after it asks for what it takes itself, and for nothing when the transport refuses it whole or an operand
     *       throws. On `async::udp::server` / `client` the name `publish` is the async base's: this member's
     *       sibling is spelled `qb::io::transport::udp::publish(data, size)` there.
     */
    char *
    publish_to(udp::identity const &to, char const *data, std::size_t size) noexcept {
        if (size > io::udp::socket::MaxDatagramSize) {
            qb::io::socket::set_last_errno(EMSGSIZE);
            return nullptr;
        }

        const auto max_write = this->max_write_buffer_size();
        const auto required  = message_storage_size(size);
        if (max_write != static_cast<std::size_t>(-1)
            && (required > max_write || (_out_buffer.size() > max_write - required && passes_the_cap(required, max_write)))) {
            qb::io::socket::set_last_errno(EMSGSIZE);
            return nullptr;
        }

        assert(!a_put_runs() && "an operand's put touched the transport it is put into: a publish_to() that queues behind its record");
        pushed_message *record = nullptr;
        try {
            record = &_out_buffer.allocate_size<pushed_message>(required - sizeof(pushed_message));
        } catch (...) { // told below: the exception's end may write the thread's error (Huly QB-1364)
        }
        if (record == nullptr) {
            qb::io::socket::set_last_errno(qb::io::socket_error_no_memory);
            return nullptr;
        }
        auto &m        = *record;
        m.ident        = to;
        m.size         = size;
        m.storage_size = required;
        // A fresh pushed_message header has just been appended as a stand-alone
        // datagram; the stream-style builder should start a new one on its next
        // append rather than coalescing with this one.
        _last_pushed_offset = kNoPendingMessage;

        auto *payload = reinterpret_cast<char *>(&m) + sizeof(pushed_message);
        if (size)
            std::memcpy(payload, data, size);
        return payload;
    }

    /**
     * @brief Close the transport: both buffers emptied and the socket closed, as `stream::close()` does -- and what
     *        described the queue of datagrams goes with it: the datagram that was being built, and on POSIX what an
     *        async object had asked of its loop for the head of that queue (Huly QB-1284).
     * @details `stream::close()` empties the queue and knows nothing of the datagram that was being built in it
     *          (`out() << x`, not yet written). Its place in the queue outlived the queue: on the transport opened
     *          again, the next `out() << x` with no `setDestination()` nor datagram read in between -- an object whose
     *          destination is set once -- took what lay at that place in the emptied buffer for its record. Measured
     *          when it did: a record with padding -- "abc" -- had it released from the EMPTY
     *          queue, whose end moved before its beginning (`pendingWrite()` read 2^64 - 5), and the append threw
     *          `std::bad_alloc`; `write()` then sent "abc", the datagram the close had dropped. With no padding --
     *          eight octets -- nothing threw: the octet appended went to the front of the buffer, over the header of
     *          a dropped datagram, the queue held eight octets and no record, and the sizes went to the place
     *          remembered; `write()` sent the remembered datagram and the octet after it -- past the buffer's
     *          allocation when that datagram ended there: a heap over-read, sent to the peer -- and the queue no longer
     *          read empty: an async object made a write at every loop pass, each one dropped. A place is now believed
     *          only while a record fits there in the queue (`datagram_begun()`), and the base's `close()` or its raw
     *          buffer, reached through `stream<io::udp::socket>`, leave nothing of it behind once they have EMPTIED
     *          the queue (this `close()` alone would leave both outcomes to the base type) -- a partial edit of
     *          that raw buffer is outside this class's contract. The datagrams queued are dropped with the queue, as
     *          before; nothing is counted for them (`dropped_writes()` counts what the system refused). And it is a
     *          seal (the class's doc): a datagram cut before the close is refused no more.
     *
     *          On POSIX the write pass an async object asked of its loop goes too -- the later try armed for a head
     *          kept for a would-block, with the count of its tries (Huly QB-1284: the try fired after the close, for a
     *          queue that no longer held its head). A `stop()` or the object's end had withdrawn it already; this is
     *          for a transport closed while its object is started -- whose watcher is the object's to stop.
     * @note It hides `stream::close()`, which is not virtual: through the base type the queue and the socket are
     *       closed the same, but nothing is sealed -- a datagram cut before stays refused until the next seal (a
     *       `write()`, a `read()` that delivers, another destination, a `publish_to()` that queues) -- and the request
     *       stays armed until it fires, for nothing: close the transport through its own type. The socket's own
     *       `transport().close()` closes the descriptor alone and keeps the queue, whose datagrams leave once the
     *       socket is opened again -- the record under construction with them.
     */
    void
    close() noexcept {
        assert(!a_put_runs() && "an operand's put touched the transport it is put into: a close() of it");
#ifndef _WIN32
        if (_write_pass)
            _write_pass->withdraw(); // nothing of the queue stays on the loop; the head's tries are zeroed there
#endif
        base_t::close();
        _last_pushed_offset = kNoPendingMessage; // a seal: a datagram cut before the close is refused no more
    }
};

// Its `disconnect()` and `close()` are the ones `detail::ends_as_a_socket` knows, their types to the letter: the end of its
// stream asks for one shutdown. A qualifier changed on either would bring the second back, and say nothing.
static_assert(qb::detail::ends_as_a_socket<qb::io::udp::socket>);

} // namespace qb::io::transport

#endif // QB_IO_TRANSPORT_UDP_H_
