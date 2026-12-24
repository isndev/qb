/**
 * @file qb/tests/io/system/udp/datagram-own-errors.cpp
 * @brief What concerns ONE datagram never ends a UDP object (Huly QB-1284).
 *
 * A UDP object serves every peer through one socket, and several conditions that concern a single datagram ended it --
 * `dispose()`, `on(event::disconnected)` -- or delivered a datagram that was not whole:
 *
 *   - an IPv6 datagram past IPv4's 65507 octets (up to 65527): a read took 65507, so Linux and macOS truncated it in
 *     silence and Windows refused it (WSAEMSGSIZE), which ended the object;
 *   - a datagram longer than the largest UDP payload (an AF_UNIX one): truncated and delivered as if whole;
 *   - a datagram longer than the room under `max_read_buffer_size()`: dropped by the transport, then the object ended
 *     with `buffer_overflow`;
 *   - a send its destination refuses (another family, a port 0, a broadcast the socket may not send, an AF_UNIX peer
 *     gone or unnamed, a datagram past the socket's buffer): the object ended;
 *   - an AF_UNIX peer that does not read: the answer its full queue refuses was retried at once, for ever, and every
 *     answer queued behind it waited -- on Linux too once the socket read unwritable, a quarter of its buffer charged
 *     to what its peers had not read, its sends still succeeding: one datagram a writability that never came, and a
 *     datagram published outside a read, or left by a pass that reached its budget, waited for the object's next read;
 *   - an answer kept for the socket's own buffer, or for the peer the socket is connected to, waited on Linux for a
 *     writability that is reported under a quarter of that buffer alone: with more than a quarter held by a peer that
 *     does not read, the peers that had filled the rest could read all of it and nothing tried the answer again; and
 *     a path named a connected socket's peer only under the length it had been bound with;
 *   - an answer the socket's own buffer refused, on Linux, was taken for a full destination's and dropped when a
 *     receiver read one datagram before the refusal was told apart; an abstract name was taken for no name;
 *   - the report of an earlier send -- on Windows the ICMP reports (WSAECONNRESET, WSAENETRESET) of a socket that
 *     reports them, on POSIX a connected socket's (ECONNREFUSED): the object ended; a `udp::socket` made from a generic
 *     socket reported them on Windows;
 *   - a read that would block rewrote the source's length (`recvfrom` set it from a length the kernel never wrote), and a
 *     datagram dropped rewrote the source;
 *   - a sender the system reports with an address longer than an endpoint holds: its length was kept, past the
 *     endpoint's storage;
 *   - an operand an object's own publish refused whole, and a publish the object itself refused -- ended, ending, its
 *     queue at its cap --, queued a record with no payload: an EMPTY datagram left, at the next write pass, in the
 *     dispatch that ended the object, or when it was started again; and a transport closed with a datagram being
 *     built kept that datagram's place in the queue it had emptied, where the next append wrote;
 *   - a datagram its queue had no room for, published through the object's own publish, was refused in silence and
 *     the object stayed connected -- where a queue AT its cap ends it, `buffer_overflow` --; a publish that queued
 *     nothing still had a write pass run, and an `eos` handed; the place of a datagram being built outlived a queue
 *     emptied through the base type; and a transport closed while its object was started left the later try of the
 *     head it held on that object's loop;
 *   - a datagram had no end: an operand refused was left out of a datagram that went on without it, and the operands
 *     after it began one that held the suffix alone; an operand that threw -- qb's own json, part-way -- left a record
 *     that no longer described the queue; what was published in a later iteration, after a restart, or in answer to
 *     a later datagram of the same peer went into a datagram begun before; and a stopped write-only object wrote what
 *     was published to it. A datagram is now what is appended for one destination between two seals, whole or not at
 *     all;
 *   - and the seal of an async object was its loop's iteration: every message one iteration published to a destination
 *     was ONE datagram, and one bad message -- too long, refused for the cap, a json that threw -- took every other
 *     message of the iteration with it, in silence, an `event::eos` handed for nothing; a chained operand passed no
 *     admission. A datagram of an async object is now what ONE publish expression appends;
 *   - and the head of an expression that a seal not the expression's own completed -- a `publish_to()`, another
 *     destination, in an operand's evaluation or in a suspension -- stayed queued with no asker once the rest of the
 *     expression was cut, on an object that only writes; and an end asked for an empty queue: an `event::eos` for
 *     output that never left;
 *   - and a handler that queued more than one datagram through what asks nothing of the loop -- `publish_to()`,
 *     `publish(data, size)`, a raw `out()` build -- had the first written and the others left with no asker, until the
 *     object's next read; an operand whose put threw after its expression had taken one had the loop asked for a
 *     datagram the expression never kept; and the debug check of a correct expression stopped a program whose
 *     translation units disagree on NDEBUG;
 *   - and an operand whose PUT touched the object it was put into -- a publish to it, another destination -- had the
 *     record's sizes written where no record was (3.3 and before the same): a build without NDEBUG now stops there, and
 *     the texts say what a put must not do -- at the touch itself (an assert once the put has returned passes a raw
 *     `out()` append from the put, a touch that a throw follows, and a CUT
 *     -- a put that fed its own builder once the object had ended, or its queue stood at the cap --, and a read from
 *     a put that delivers nothing is no touch);
 *   - and an object that ended ITSELF -- `disconnect()`, a queue past its cap -- and was started again on the socket it
 *     keeps sent nothing more on it on Linux, nor on a socket connected to its peer on macOS: its teardown shut that
 *     socket down for sending as it shuts a stream's (3.3, for every transport), and its first write ended it a second
 *     time; and a send its socket refused with EPIPE ended the object -- on Linux an AF_UNIX peer that shut its
 *     receiving side answers it, ONE peer of an object that serves every peer.
 *
 * Each case is red on the tree before the fix, at its own assertion, or held by a mutant of the fix -- on the platforms
 * its comment names: a connected socket's empty destination is Linux's and macOS's (both measured -- Winsock sent it
 * before), its answer to its peer macOS's (Linux and Windows send to the one named). One case is neither: a transport
 * was never copied nor moved, and the case that says so pins what its base alone forbade.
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
 * @ingroup Tests
 */

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <ostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif
#if defined(__linux__)
#include <linux/sockios.h> // SIOCOUTQ
#endif

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/async/udp/server.h>
#include <qb/io/protocol/text.h>
#include <qb/io/stream.h>
#include <qb/io/system/sys__socket.h>
#include <qb/io/transport/udp.h>
#include <qb/io/udp/socket.h>
#include <qb/json.h>

#include "../../shared/log_writer_drain.h"
#include "../../shared/loop_kill.h"
#if defined(QB_DATAGRAM_CASES) && QB_DATAGRAM_CASES == 3 && defined(__linux__)
#include "qb_test_global_allocation.h" // the twenty global allocation forms, replaced: admit() below refuses them on demand

namespace datagram_own_errors_test {
/// Every allocation is refused while set: a write pass whose request cannot be made. How many were.
inline bool        refuses_allocations = false;
inline std::size_t refused_allocations = 0;
} // namespace datagram_own_errors_test

bool
qb::test::global_allocation::admit(std::size_t) noexcept {
    if (!datagram_own_errors_test::refuses_allocations)
        return true;
    ++datagram_own_errors_test::refused_allocations;
    return false;
}
#endif

// ONE source, THREE binaries (Huly QB-1284). The cases of this file wait on purpose -- a
// loop pumped for 150 ms to see that nothing is asked, a read of nothing for 200 ms --, and one binary ran them all: 57
// s under the sanitizers and 61 s on macOS, half the system tier's 120 s, and more with each case added. Each
// binary registers one part of the cases (`QB_DATAGRAM_CASES`, set by tests/io/system/CMakeLists.txt), all of them the
// fixtures and the shared bodies above the cases:
//   1  datagram-own-errors   what concerns ONE datagram never ends the object: the reads, the sends, an AF_UNIX peer's
//                            queue, what a publish refuses and what a close drops, the raw transport's seals; and
//                            the socket an object that ended itself keeps, as it is
//   2  datagram-expression   a datagram of an async object is ONE publish expression, whole or not
//                            at all
//   3  datagram-loop         what an expression asks of its loop and what it keeps, the debug check of the loop's
//                            passes, what a handler queued
#if defined(__linux__)
namespace qb::io::udp {
/// `udp::socket`'s friend: what the datagram transport asks of its socket, asked by the cases below. Defined in the
/// namespace: a friend declaration alone names no class a qualified definition could find (g++ refuses that spelling).
struct socket_test_peer {
    static int
    write_again(socket const &from, const void *data, std::size_t len, qb::io::endpoint const &to, bool &its_destination) noexcept {
        return from.write_again(data, len, to, its_destination);
    }
};
} // namespace qb::io::udp
#endif

#ifndef QB_DATAGRAM_CASES
#error "QB_DATAGRAM_CASES=<1|2|3> names the part of this file's cases a binary registers (tests/io/system/CMakeLists.txt)"
#endif
// Any other value compiles the fixtures and no case: a binary of no case, which gtest answers 0 for.
#if QB_DATAGRAM_CASES < 1 || QB_DATAGRAM_CASES > 3
#error "QB_DATAGRAM_CASES is 1, 2 or 3: another value registers no case of this file, and a binary of no case passes"
#endif

using namespace std::chrono_literals;

namespace datagram_own_errors_test {
/// A UDP object composed as `async::udp::server` and `async::udp::client` compose theirs -- `async::io` over
/// `transport::udp`, its protocol switched in at construction, its watcher stopped before the transport closes --,
/// built on the two DIRECTLY. Such a class is its own component: the `write()` it declares is the one its loop calls,
/// so a fixture counts every write its loop attempts -- one that meets a full buffer, each retry in a pass -- beside
/// the ones a case makes by hand, refuses one, or takes nothing, with no hook in the library. On the stock
/// `udp::server` or `udp::client` too, the loop calls the class's own `write()` when its io base can use it.
template <typename Derived>
class its_own_component
    : public qb::io::async::io<Derived>
    , public qb::io::transport::udp {
public:
    constexpr static const bool has_server = false;
    using qb::io::async::io<Derived>::publish;

    QB_NO_SANITIZE_VPTR
    its_own_component() {
        this->template switch_protocol<typename Derived::Protocol>(static_cast<Derived &>(*this));
    }
    ~its_own_component() {
        this->_async_event.stop(); // before transport::udp, a later base, closes the socket
    }
};

using steady = std::chrono::steady_clock;

/// `read_within()` found no datagram.
constexpr int kNeverReady = INT_MIN;

/// The loop, run until `done()` or the budget.
template <typename Done>
[[nodiscard]] bool
pump_until(Done &&done, std::chrono::milliseconds budget = 5000ms) {
    const auto deadline = steady::now() + budget;
    while (!done()) {
        if (steady::now() >= deadline)
            return false;
        qb::io::async::run(EVRUN_NOWAIT);
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

/// Clears this thread's listener when its scope is left, however it is left: a shape of a case that ends on a fatal
/// failure leaves the shape after it a clean loop, as one that ends well does.
struct clears_the_listener {
    clears_the_listener()                                       = default;
    clears_the_listener(const clears_the_listener &)            = delete;
    clears_the_listener &operator=(const clears_the_listener &) = delete;
    ~clears_the_listener() {
        qb::io::async::listener::current.clear();
    }
};

/// One read of the transport once its socket is readable, within the budget: what read() returned, or kNeverReady.
inline int
read_within(qb::io::transport::udp &receiver, std::chrono::milliseconds budget = 2000ms) {
    const auto deadline = steady::now() + budget;
    do {
        if (qb::io::socket::handle_read_ready(receiver.transport().native_handle(), 5ms) > 0)
            return receiver.read();
    } while (steady::now() < deadline);
    return kNeverReady;
}

/// `size` octets that tell a truncation and a shift apart.
inline std::string
pattern(std::size_t size) {
    std::string out(size, '\0');
    for (std::size_t i = 0; i < size; ++i)
        out[i] = static_cast<char>('a' + static_cast<int>((i * 7u + i / 251u) % 26u));
    return out;
}

[[nodiscard]] inline bool
ipv6_loopback_available() {
    qb::io::udp::socket probe;
    return probe.bind_v6(0, "::1") == 0;
}

/// A socket that sends from the loopback of `af`, with buffers a 64 KiB datagram fits in (Windows' default is 64 KiB).
inline void
open_sender(qb::io::udp::socket &sender, int af) {
    ASSERT_TRUE(sender.init(af));
    ASSERT_EQ(sender.bind(af == AF_INET6 ? qb::io::endpoint().as_in("::1", 0) : qb::io::endpoint().as_in("127.0.0.1", 0)), 0);
    ASSERT_EQ(sender.set_buffer_size(1u << 20), 0);
}

/// A transport bound on the IPv4 loopback, to receive what an object sends.
inline void
open_receiver(qb::io::transport::udp &receiver) {
    ASSERT_TRUE(receiver.transport().init());
    ASSERT_EQ(receiver.transport().bind_v4(0, "127.0.0.1"), 0);
}

inline qb::io::endpoint
loopback_of(qb::io::transport::udp &t) {
    return qb::io::endpoint().as_in("127.0.0.1", t.transport().local_endpoint().port());
}

/// A port of the loopback no socket is bound to (bound, read back, closed).
inline unsigned short
closed_port_v4() {
    qb::io::udp::socket probe;
    if (probe.bind_v4(0, "127.0.0.1") != 0)
        return 0;
    const auto port = probe.local_endpoint().port();
    probe.close();
    return port;
}

/// A protocol that frames a datagram whole: its message is everything the read put in the input buffer.
template <typename IO>
class WholeDatagram : public qb::io::async::AProtocol<IO> {
public:
    struct message {
        std::string payload;
    };

    explicit WholeDatagram(IO &io) noexcept
        : qb::io::async::AProtocol<IO>(io) {}

    std::size_t
    getMessageSize() noexcept final {
        return this->_io.in().size();
    }
    void
    onMessage(std::size_t size) final {
        this->_io.on(message{std::string(this->_io.in().begin(), size)});
    }
    void
    reset() noexcept final {}
};

/// What a server's handler awaits before it answers "lookup": until `count` datagrams have been handed
/// to it -- another peer's among them --, a millisecond at a time, two seconds at most; then the value looked up.
inline qb::io::async::task<std::string_view>
looked_up(std::vector<std::string> const *received, std::size_t const count) {
    for (int i = 0; i < 2000 && received->size() < count; ++i)
        co_await qb::io::async::sleep(1ms);
    co_return std::string_view("42");
}

/// The datagrams a server answers "burst" with: more than one write pass writes.
constexpr int kBurst = 70;

/// The `i`th datagram of that burst, three octets.
inline std::string
burst_word(int i) {
    return std::string{'b', static_cast<char>('0' + i / 10), static_cast<char>('0' + i % 10)};
}

/// An async UDP server that records what it is handed and how it ends; it answers its sender "pong" to "reply", 4096
/// octets to "big", 1024 to "big1k", three datagrams -- "one", "two", "six" -- to "three", and `kBurst` of them to
/// "burst"; to "leave" it disconnects, THEN publishes "late" -- which its publish refuses. Through its own publish
/// (`*this << x`, never `publish_to()`): "answer" to "answer"; to "throw-published", "HDR:" in a statement of its
/// own, and then it throws; to "too-long", examples/02-io/04-udp.cpp's answer -- "Response to: ", the text, "\n" --
/// with a text past `MaxDatagramSize`; to "past-cap", "HDR:" and a body of 64 octets (the case sets a cap the body
/// passes). Through the RAW transport (`out() << x`): to "throw", "HDR:" and then it throws. To "throw-early" it throws
/// before it publishes anything. To "lookup" and "lookup-unsaved" it answers "answer:42" after an await (`look_up()`).
/// What asks NOTHING of the loop, more than one datagram a handler: to "notify", `publish_to()` twice --
/// "ack" to its sender and "note" to `notice_to`, another peer --; to "raw-then", a raw `out()` build, "raw", then
/// `publish("two", 3)`, which seals it; to "raw-too-long", a raw build of "HDR:" and a text past `MaxDatagramSize`,
/// which is cut, and nothing else; to "raw-too-long-bye" the same build, then `close_after_deliver()`.
/// It counts the writes the async layer makes (a pass that spins on its queue counts one a pass), the `event::eos` it
/// is handed and the answers published after an await.
class Server : public its_own_component<Server> {
public:
    using Protocol = WholeDatagram<Server>;

    std::vector<std::string> received;
    std::size_t              disconnected_events = 0;
    int                      disconnect_reason   = 0;
    std::size_t              writes              = 0;
    std::size_t              eos_events          = 0;
    std::size_t              answered            = 0;
    qb::io::endpoint         notice_to;          ///< Where "notify" sends its second datagram.
    int                      head_writes_on = 0; ///< An application's name: whether the head of the queue writes on is the transport's to say.

    int
    write() noexcept {
        ++writes;
        return qb::io::transport::udp::write();
    }
    /// Ends the object at once, as its io dispatch would: `dispose()`, from outside the loop.
    void
    end_now() noexcept {
        this->disconnect_now();
    }
    /// Whether the watcher is started -- on its loop, dispatched what the system reports.
    [[nodiscard]] bool
    watching() const noexcept {
        return this->_async_event.is_active();
    }
    /// Feeds the watcher a readability, as the loop does when the system reports one: dispatched in the iteration
    /// that feeds it, from a watcher of that iteration.
    void
    feed_readability() noexcept {
        this->_async_event.feed_event(EV_READ);
    }
    void
    on(Protocol::message &&msg) {
        received.push_back(std::move(msg.payload));
        std::string const &asked = received.back();
        if (asked == "reply")
            static_cast<void>(qb::io::transport::udp::publish("pong", 4));
        else if (asked == "big" || asked == "big1k") {
            const std::string answer(asked == "big" ? 4096u : 1024u, 'b');
            static_cast<void>(qb::io::transport::udp::publish(answer.data(), answer.size()));
        } else if (asked == "three") {
            for (char const *word : {"one", "two", "six"})
                static_cast<void>(qb::io::transport::udp::publish(word, 3));
        } else if (asked == "notify") {
            static_cast<void>(publish_to(this->getSource(), "ack", 3));
            static_cast<void>(publish_to(notice_to, "note", 4));
        } else if (asked == "raw-then") {
            this->out() << std::string_view("raw"); // a raw build, left open
            static_cast<void>(qb::io::transport::udp::publish("two", 3));
        } else if (asked == "raw-too-long" || asked == "raw-too-long-bye") {
            this->out() << std::string_view("HDR:") << std::string(qb::io::udp::socket::MaxDatagramSize, 'r');
            if (asked == "raw-too-long-bye")
                this->close_after_deliver();
        } else if (asked == "raw-too-long-then-ok") { // a raw build that is cut, then the answer in an expression
            this->out() << std::string_view("HDR:") << std::string(qb::io::udp::socket::MaxDatagramSize, 'r');
            *this << std::string_view("ok");
        } else if (asked == "burst") {
            for (int i = 0; i < kBurst; ++i)
                static_cast<void>(qb::io::transport::udp::publish(burst_word(i).data(), 3));
        } else if (asked == "leave") {
            this->disconnect();
            *this << std::string_view("late");
        } else if (asked == "answer")
            *this << std::string_view("answer");
        else if (asked == "throw") {
            this->out() << std::string_view("HDR:"); // a raw build, left open
            throw std::runtime_error("the handler threw after it began its answer");
        } else if (asked == "throw-published") {
            *this << std::string_view("HDR:"); // a datagram of its own, complete at the end of the statement
            throw std::runtime_error("the handler threw after it published");
        } else if (asked == "throw-early")
            throw std::runtime_error("the handler threw before it published anything");
        else if (asked == "too-long")
            *this << std::string_view("Response to: ") << std::string(qb::io::udp::socket::MaxDatagramSize, 't') << std::string_view("\n");
        else if (asked == "past-cap")
            *this << std::string_view("HDR:") << std::string(64, 'B');
        else if (asked == "lookup" || asked == "lookup-unsaved")
            look_up(asked == "lookup");
    }
    /// The answer to "lookup" published after an await -- which lasts until another datagram has been read.
    /// `saved`: the texts' shape -- `getSource()` saved before the await and made the destination again after it;
    /// otherwise the bare one, `auto v = co_await f(); *this << a << v;`, which answers the destination every read that
    /// delivers sets: the sender of the LAST datagram read.
    void
    look_up(bool const saved) {
        qb::io::async::coro_scheduler().spawn(
            [this, saved, to = this->getSource(), count = received.size() + 1]() -> qb::io::async::task<void> {
                const auto value = co_await looked_up(&received, count);
                if (saved)
                    this->setDestination(to);
                *this << std::string_view("answer:") << value;
                ++answered;
            });
    }
    void
    on(qb::io::async::event::eos &&) {
        ++eos_events;
    }
    void
    on(qb::io::async::event::disconnected &&event) {
        ++disconnected_events;
        disconnect_reason = event.reason;
    }
};

/// The server of examples/02-io/04-udp.cpp: lines (`qb::protocol::text::command`), each answered `*this << "Response
/// to: " << text << Protocol::end` -- one datagram a line, two lines of one request two answers. It counts the
/// `event::eos` it is handed.
class TextServer : public qb::io::async::udp::server<TextServer> {
public:
    using Protocol = qb::protocol::text::command<TextServer>;

    std::size_t lines      = 0;
    std::size_t eos_events = 0;

    void
    on(Protocol::message &&msg) {
        ++lines;
        *this << "Response to: " << msg.text << Protocol::end;
    }
    void
    on(qb::io::async::event::eos &&) {
        ++eos_events;
    }
};

/// A UDP server that answers every datagram with three -- "one", "two", "six", through the transport's `publish(data,
/// size)`, which asks nothing of the loop -- and ENDS at the end of the read that handed the datagram over
/// (`on(event::eof)`: after the handler of the message, before the dispatch's write half). Not from the handler of the
/// message itself: a `disconnect()` made there has writability asked by the read pass, which flushes what a handler
/// queued before it ended its object, as a stream's does. It counts what it is handed, its writes and its ends.
class LeavesAtTheReadsEnd : public its_own_component<LeavesAtTheReadsEnd> {
public:
    using Protocol = WholeDatagram<LeavesAtTheReadsEnd>;

    std::size_t received            = 0;
    std::size_t disconnected_events = 0;
    std::size_t writes              = 0;

    int
    write() noexcept {
        ++writes;
        return qb::io::transport::udp::write();
    }
    void
    on(Protocol::message &&) {
        ++received;
        for (char const *word : {"one", "two", "six"})
            static_cast<void>(qb::io::transport::udp::publish(word, 3));
    }
    void
    on(qb::io::async::event::eof &&) {
        this->disconnect();
    }
    void
    on(qb::io::async::event::disconnected &&) {
        ++disconnected_events;
    }
};

/// How a handler of `Paced` queues its datagrams.
enum class queued { statements, publish, publish_to, raw };

/// How a handler of `Paced` ends its object once it has queued its answers.
enum class ends { never, disconnects, stops };

/// A datagram object that serves every peer, its own component (`its_own_component`): the `write()` it declares is
/// the one its loop calls. Its handler answers every request with `per_request` datagrams of three octets, queued
/// `how` -- a statement each (`*this << word`), a `publish(word)` each, a `publish_to()` each, or raw `out()` builds,
/// each sealed by the next one's destination --, to its sender or, with `several`, to its sender and to `other` in
/// turn; then it may end its object (`then`). It keeps the longest queue a handler left (`peak`, in octets), and
/// counts what it is handed, the writes the async layer makes, and its ends. `refuse` of its next writes, and every
/// write once it has made `refuse_after`, are answered a would-block, the queue as it stands: a socket that takes
/// nothing. While `idle` its `write()` answers 0 and sends nothing, the queue as it stands too: a `write()` that takes
/// nothing and reports no refusal (`idled` counts those calls). With `cuts_first` its handler begins with a raw build
/// past `MaxDatagramSize`, which is cut: its mark is queued before the answers.
class Paced : public its_own_component<Paced> {
public:
    using Protocol = WholeDatagram<Paced>;

    std::size_t                      per_request = 1;
    queued                           how         = queued::statements;
    bool                             several     = false;
    qb::io::transport::udp::identity other;
    ends                             then                = ends::never;
    std::size_t                      refuse              = 0;
    std::size_t                      refuse_after        = static_cast<std::size_t>(-1);
    bool                             idle                = false;
    bool                             cuts_first          = false;
    std::size_t                      idled               = 0;
    std::size_t                      received            = 0;
    std::size_t                      writes              = 0;
    std::size_t                      refused             = 0;
    std::size_t                      peak                = 0;
    std::size_t                      disconnected_events = 0;
    int                              disconnect_reason   = 0;

    int
    write() noexcept {
        if (idle) {
            ++idled;
            return 0;
        }
        if (refuse != 0 || writes >= refuse_after) {
            if (refuse != 0)
                --refuse;
            ++refused;
#ifdef _WIN32
            qb::io::socket::set_last_errno(WSAEWOULDBLOCK);
#else
            qb::io::socket::set_last_errno(EAGAIN);
#endif
            return -1;
        }
        ++writes;
        return qb::io::transport::udp::write();
    }
    /// Whether readability is watched.
    [[nodiscard]] bool
    is_reading() const noexcept {
        return (this->_async_event.events & EV_READ) != 0;
    }
    void
    on(Protocol::message &&) {
        ++received;
        constexpr std::string_view word{"abc"};
        const auto                 sender = this->getSource();
        if (cuts_first)
            this->out() << std::string_view("HDR:") << std::string(qb::io::udp::socket::MaxDatagramSize, 'r');
        for (std::size_t i = 0; i < per_request; ++i) {
            auto const &to = several && (i & 1u) != 0 ? other : sender;
            switch (how) {
                case queued::statements:
                    this->setDestination(to);
                    *this << word;
                    break;
                case queued::publish:
                    this->setDestination(to);
                    this->publish(word);
                    break;
                case queued::publish_to:
                    static_cast<void>(this->publish_to(to, word.data(), word.size()));
                    break;
                case queued::raw:
                    this->setDestination(to); // another destination than the last build's: its seal
                    this->out() << word;
                    break;
            }
        }
        peak = std::max(peak, this->pendingWrite());
        if (then == ends::disconnects)
            this->disconnect();
        else if (then == ends::stops)
            this->stop();
    }
    void
    on(qb::io::async::event::disconnected &&event) {
        ++disconnected_events;
        disconnect_reason = event.reason;
    }
};

/// A second watcher of the thread's loop, served once an iteration -- a timer of no delay, armed again each time it
/// fires: it counts its turns, and keeps the most writes `server` made between two of them.
struct counts_its_turns {
    explicit counts_its_turns(Paced &server)
        : _server(server)
        , _seen(server.writes)
        , _watcher(qb::io::async::listener::current.loop()) {
        _watcher.set<counts_its_turns, &counts_its_turns::on>(this);
        _watcher.start(0., 0.);
    }
    counts_its_turns(const counts_its_turns &)            = delete;
    counts_its_turns &operator=(const counts_its_turns &) = delete;
    ~counts_its_turns() {
        _watcher.stop();
    }
    void
    on(ev::timer &, int) {
        ++turns;
        most_between_two = std::max(most_between_two, _server.writes - _seen);
        _seen            = _server.writes;
        _watcher.start(0., 0.);
    }
    std::size_t turns            = 0;
    std::size_t most_between_two = 0;

private:
    Paced      &_server;
    std::size_t _seen;
    ev::timer   _watcher;
};

/// An async UDP client that records what it is handed and how it ends, and counts the writes the async layer makes.
class Client : public its_own_component<Client> {
public:
    using Protocol = WholeDatagram<Client>;

    std::vector<std::string> received;
    std::size_t              disconnected_events = 0;
    std::size_t              writes              = 0;
    std::size_t              eos_events          = 0;

    int
    write() noexcept {
        ++writes;
        return qb::io::transport::udp::write();
    }
    /// Ends the object at once, as its io dispatch would: `dispose()`, from outside the loop.
    void
    end_now() noexcept {
        this->disconnect_now();
    }
    /// What libev's fd_kill() does to the watcher of a descriptor its backend refused: stops it, and feeds it an error
    /// with a readability and a writability.
    void
    killed_as_fd_kill_does() noexcept {
        qb::io::test::plant_the_loops_kill(this->_async_event);
    }
    void
    on(Protocol::message &&msg) {
        received.push_back(std::move(msg.payload));
    }
    void
    on(qb::io::async::event::eos &&) {
        ++eos_events;
    }
    void
    on(qb::io::async::event::disconnected &&) {
        ++disconnected_events;
    }
};

/// A read-only datagram object: `async::input` on `transport::udp`.
class InputOnly
    : public qb::io::async::input<InputOnly>
    , public qb::io::transport::udp {
public:
    using Protocol = WholeDatagram<InputOnly>;

    std::vector<std::string> received;
    std::size_t              disconnected_events = 0;

    InputOnly() {
        this->template switch_protocol<Protocol>(*this);
    }
    ~InputOnly() {
        this->_async_event.stop(); // before transport::udp, a later base, closes the socket
    }
    /// What libev's fd_kill() does to the watcher of a descriptor its backend refused (`Client::killed_as_fd_kill_does()`).
    void
    killed_as_fd_kill_does() noexcept {
        qb::io::test::plant_the_loops_kill(this->_async_event);
    }

    void
    on(Protocol::message &&msg) {
        received.push_back(std::move(msg.payload));
    }
    void
    on(qb::io::async::event::disconnected &&) {
        ++disconnected_events;
    }
};

/// A write-only datagram object: `async::output` on `transport::udp`. It counts the writes the async layer makes and
/// the `event::eos` it is handed.
class OutputOnly
    : public qb::io::async::output<OutputOnly>
    , public qb::io::transport::udp {
public:
    std::size_t  disconnected_events = 0;
    std::size_t  writes              = 0;
    std::size_t  eos_events          = 0;
    bool         end_at_eos          = false; ///< `on(event::eos)` ends the object itself
    int          told_reason         = -99;
    std::uint8_t _head_tries         = 0; ///< An application's name must not replace the transport's retry count.

    int
    write() noexcept {
        ++writes;
        return qb::io::transport::udp::write();
    }
    /// Ends the object at once, as its io dispatch would: `dispose()`, from outside the loop.
    void
    end_now() {
        this->dispose();
    }
    /// Stops the watcher behind the object's back, as a class derived from the async base may: no `stop()`.
    void
    halt_watcher() noexcept {
        this->_async_event.stop();
    }
    /// What libev's fd_kill() does to the watcher of a descriptor its backend refused (`Client::killed_as_fd_kill_does()`).
    void
    killed_as_fd_kill_does() noexcept {
        qb::io::test::plant_the_loops_kill(this->_async_event);
    }
    /// Feeds the watcher a writability, as the loop does when the system reports one.
    void
    feed_writability() noexcept {
        this->_async_event.feed_event(EV_WRITE);
    }
    /// Whether the watcher is started -- on its loop, dispatched what the system reports.
    [[nodiscard]] bool
    watching() const noexcept {
        return this->_async_event.is_active();
    }

    ~OutputOnly() {
        this->_async_event.stop();
    }

    void
    on(qb::io::async::event::eos &&) {
        ++eos_events;
        if (end_at_eos)
            this->disconnect();
    }
    void
    on(qb::io::async::event::disconnected &&e) {
        ++disconnected_events;
        told_reason = e.reason;
    }
};

/// A write-only datagram object whose `write()` -- an application's own, which the async layer calls -- throws at its
/// second call, and only there.
class ThrowingOutput
    : public qb::io::async::output<ThrowingOutput>
    , public qb::io::transport::udp {
public:
    std::size_t disconnected_events = 0;
    std::size_t writes              = 0;

    int
    write() {
        if (++writes == 2)
            throw std::runtime_error("the object's own write() threw");
        return qb::io::transport::udp::write();
    }

    ~ThrowingOutput() {
        this->_async_event.stop();
    }

    void
    on(qb::io::async::event::disconnected &&) {
        ++disconnected_events;
    }
};

/// An operand whose PUT -- its `qb::allocator::pipe<char>::put<T>`, the hook the texts name for a type of an
/// application's own -- publishes "p" to a transport, then writes "x": to ANOTHER object, which a put may do; or to the
/// very object it is being put into, which it must not.
struct PublishesFromItsPut {
    qb::io::transport::udp *transport;
    qb::io::endpoint        to;
};

/// What an operand's put does to a transport before it writes "x": every touch a put must
/// not make of the transport it is being put into -- each stopped WHERE it is made in a build without NDEBUG --, and
/// what touches nothing of it.
enum class put_touch {
    raw_append,            ///< `out() << "y"`: an append nested in the append that runs the put
    publish_to_then_throw, ///< `publish_to()`, then a throw: no line after the put sees it
    expression,            ///< a publish expression to the async object over it: its construction seals
    write,                 ///< `write()`
    another_destination,   ///< `setDestination()` to another destination
    close,                 ///< `close()`
    read,                  ///< a `read()`: a touch when it DELIVERS a datagram, none when it delivers nothing
    empties_the_queue,     ///< the queue emptied through the BASE type, which no member of the transport sees
    nothing_of_it,         ///< the same destination set again, and a `publish_to()` the transport refuses
    refused_append,        ///< a raw `out()` append the transport refuses, past `MaxDatagramSize`: its own guard cuts
};

/// An operand whose put touches `transport` as `how` says, then writes "x".
struct TouchesFromItsPut {
    qb::io::transport::udp *transport;
    OutputOnly             *object; ///< the async object over it, for `put_touch::expression` alone
    qb::io::endpoint        to;
    put_touch               how;
    int                    *answer = nullptr; ///< where a put that reads leaves what its `read()` answered
};

/// What a publish to a write-only object returns: the builder of ONE datagram.
using writer_builder = decltype(std::declval<qb::io::async::output<OutputOnly> &>().publish());

/// An operand whose put FEEDS THE BUILDER IT IS BEING PUT INTO -- a publish to its own object, which a put must not
/// make -- once that builder's admission can only refuse: the object ended (`disconnect()`),
/// or its queue set at the write-buffer cap. No append is reached: the admission's refusal CUTS the datagram -- the
/// record the append that runs this put is half-way through. Then the put writes "z" where that record was and, when
/// asked, throws, so that no line after the put is reached.
struct FeedsTheBuilderItIsPutInto {
    OutputOnly     *object;
    writer_builder *builder;
    bool            at_the_cap;  ///< the admission refuses for the write-buffer cap; otherwise for an object that ends
    bool            then_throws; ///< the put throws once it has written
};

/// An operand whose put appends `inner` to ANOTHER transport, through that one's raw `out()`, then writes "x": two
/// puts run at once, one inside the other -- and `inner`'s may touch the transport the outer one is put into.
struct PutsIntoAnother {
    qb::io::transport::udp *other;
    PublishesFromItsPut     inner;
};

} // namespace datagram_own_errors_test

namespace qb::allocator {
template <>
pipe<char> &
pipe<char>::put<datagram_own_errors_test::PublishesFromItsPut>(const datagram_own_errors_test::PublishesFromItsPut &operand) {
    static_cast<void>(operand.transport->publish_to(operand.to, "p", 1));
    return put(std::string_view("x"));
}

template <>
pipe<char> &
pipe<char>::put<datagram_own_errors_test::TouchesFromItsPut>(const datagram_own_errors_test::TouchesFromItsPut &operand) {
    using datagram_own_errors_test::put_touch;
    auto &transport = *operand.transport;
    switch (operand.how) {
        case put_touch::raw_append:
            transport.out() << std::string_view("y");
            break;
        case put_touch::publish_to_then_throw:
            static_cast<void>(transport.publish_to(operand.to, "p", 1));
            throw std::runtime_error("the put threw after it touched");
        case put_touch::expression:
            *operand.object << std::string_view("y");
            break;
        case put_touch::write:
            static_cast<void>(transport.write());
            break;
        case put_touch::another_destination:
            transport.setDestination(operand.to);
            break;
        case put_touch::close:
            transport.close();
            break;
        case put_touch::read: {
            const int answer = transport.read();
            if (operand.answer != nullptr)
                *operand.answer = answer;
            break;
        }
        case put_touch::empties_the_queue:
            static_cast<qb::io::stream<qb::io::udp::socket> &>(transport).out().reset();
            break;
        case put_touch::nothing_of_it: {
            static const std::string too_long(qb::io::udp::socket::MaxDatagramSize + 1u, 'p');
            transport.setDestination(operand.to);                                                  // the destination it has: no seal
            static_cast<void>(transport.publish_to(operand.to, too_long.data(), too_long.size())); // refused: nothing queued, no seal
            break;
        }
        case put_touch::refused_append: {
            static const std::string too_long(qb::io::udp::socket::MaxDatagramSize + 1u, 'q');
            transport.out() << too_long; // refused: that transport's own guard cuts its datagram, inside this put
            break;
        }
    }
    return put(std::string_view("x"));
}

template <>
pipe<char> &
pipe<char>::put<datagram_own_errors_test::FeedsTheBuilderItIsPutInto>(const datagram_own_errors_test::FeedsTheBuilderItIsPutInto &operand) {
    if (operand.at_the_cap)
        operand.object->set_max_write_buffer_size(1); // the record this put is written into is past it already
    else
        operand.object->disconnect();
    *operand.builder << std::string_view("y"); // refused by the builder's admission, which cuts the datagram
    put(std::string_view("z"));
    if (operand.then_throws)
        throw std::runtime_error("the put threw after its builder's admission cut the datagram");
    return *this;
}

template <>
pipe<char> &
pipe<char>::put<datagram_own_errors_test::PutsIntoAnother>(const datagram_own_errors_test::PutsIntoAnother &operand) {
    operand.other->out() << operand.inner;
    return put(std::string_view("x"));
}
} // namespace qb::allocator

namespace datagram_own_errors_test {

#ifdef _WIN32
/// Turns the port-unreachable report back on, as a socket made outside `udp::socket` has it.
inline void
report_port_unreachable(socket_type handle) {
    BOOL  on    = TRUE;
    DWORD bytes = 0;
    ASSERT_EQ(::WSAIoctl(handle, SIO_UDP_CONNRESET, &on, sizeof(on), nullptr, 0, &bytes, nullptr, nullptr), 0);
}
#endif

#ifndef _WIN32
/// Raw descriptors of a case, closed with it.
struct descriptors {
    descriptors()                               = default;
    descriptors(const descriptors &)            = delete;
    descriptors &operator=(const descriptors &) = delete;
    ~descriptors() {
        for (const int fd : fds)
            ::close(fd);
    }
    /// Keeps `fd`, to close it, and returns it.
    int
    add(int fd) {
        if (fd >= 0)
            fds.push_back(fd);
        return fd;
    }
    std::vector<int> fds;
};
#endif

#if !defined(_WIN32) && defined(QB_ENABLE_UDS) && QB__HAS_UDS // Windows has no Unix datagram socket: here and below
/// The timers armed on this thread's loop: the write pass a datagram object asks of it is one.
inline int
timers_armed() {
    return *ev_timer_count_addr(static_cast<struct ev_loop *>(qb::io::async::listener::current.loop()));
}

/// A path for an AF_UNIX socket of this case, removed before and after -- of exactly `length` octets when one is asked,
/// its tail a filler.
struct unix_path {
    explicit unix_path(std::string_view suffix, std::size_t length = 0)
        : path("/tmp/qb-doe-" + std::to_string(::getpid()) + "-" + std::string(suffix)) {
        if (path.size() < length)
            path.append(length - path.size(), 'f');
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
    unix_path(const unix_path &)            = delete;
    unix_path &operator=(const unix_path &) = delete;
    ~unix_path() {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
    [[nodiscard]] qb::io::endpoint
    endpoint() const {
        return qb::io::endpoint().as_un(path.c_str());
    }
    std::string path;
};

/// The lengths one AF_UNIX path is passed to the system with: its octets and one NUL, as `endpoint::as_un()` counts
/// them; the whole of a `sockaddr_un`, padded with NULs; `SUN_LEN()`, no NUL counted. One name, three addresses.
enum class path_length { with_nul, whole_sockaddr, sun_len };

[[nodiscard]] inline char const *
to_text(path_length how) {
    return how == path_length::with_nul ? "its octets and a NUL" : how == path_length::whole_sockaddr ? "a whole sockaddr_un" : "SUN_LEN()";
}

/// The AF_UNIX address of `path`, of the length asked.
[[nodiscard]] inline qb::io::endpoint
unix_address(std::string const &path, path_length how) {
    sockaddr_un name{};
    name.sun_family = AF_UNIX;
    std::memcpy(name.sun_path, path.data(), std::min(path.size(), sizeof(name.sun_path) - 1));
    const std::size_t named = offsetof(sockaddr_un, sun_path) + std::min(path.size(), sizeof(name.sun_path) - 1);
    return qb::io::endpoint().as_is_raw(&name, how == path_length::whole_sockaddr ? sizeof(sockaddr_un)
                                               : how == path_length::with_nul     ? named + 1
                                                                                  : named);
}
#endif

#if defined(__linux__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
/// What is charged to an AF_UNIX socket -- what it sent that no receiver has read yet (`SIOCOUTQ`) --, -1 untold.
inline int
charged_to(int fd) {
    int charged = -1;
    return ::ioctl(fd, SIOCOUTQ, &charged) == 0 ? charged : -1;
}
/// Its send buffer (`SO_SNDBUF`, as the kernel keeps it: twice what was set), -1 untold.
inline int
send_buffer_of(int fd) {
    int       whole = -1;
    socklen_t size  = sizeof(whole);
    return ::getsockopt(fd, SOL_SOCKET, SO_SNDBUF, &whole, &size) == 0 ? whole : -1;
}
/// Whether the system reports `fd` writable -- an AF_UNIX datagram socket, on Linux, only under a quarter of its send
/// buffer charged.
inline bool
reported_writable(int fd) {
    pollfd own{fd, POLLOUT, 0};
    return ::poll(&own, 1, 0) > 0 && (own.revents & POLLOUT) != 0;
}

/// How many datagrams the system queues at an AF_UNIX socket not connected to their sender, less one
/// (net.unix.max_dgram_qlen of this network namespace: 10 by default, 512 where systemd raised it); -1 untold.
inline long
unix_dgram_qlen() {
    long          qlen = -1;
    std::ifstream sysctl{"/proc/sys/net/unix/max_dgram_qlen"};
    sysctl >> qlen;
    return sysctl ? qlen : -1;
}

/// An ABSTRACT AF_UNIX address of this case: a first octet of '\0', then its name, to the address's length -- a name as
/// a path is one, which only Linux has.
inline qb::io::endpoint
abstract_address(std::string_view suffix) {
    const std::string text = "qb-doe-" + std::to_string(::getpid()) + "-" + std::string(suffix);
    sockaddr_un       name{};
    name.sun_family = AF_UNIX;
    std::memcpy(name.sun_path + 1, text.data(), text.size());
    return qb::io::endpoint().as_is_raw(&name, offsetof(sockaddr_un, sun_path) + 1 + text.size());
}

/// A `udp::socket` that can be asked from a test what the datagram transport asks of its own about a refused send
/// (`write_again()`: no application's call).
struct RefusedSend : qb::io::udp::socket {
    using qb::io::udp::socket::socket;
    int
    write_again(const void *data, std::size_t len, qb::io::endpoint const &to, bool &its_destination) const noexcept {
        return qb::io::udp::socket_test_peer::write_again(*this, data, len, to, its_destination);
    }
};

/// Fills the queue of the AF_UNIX socket at `to` from other sockets -- a few datagrams each, "f", so that a refusal is
/// the destination's queue, never a filler's own buffer -- until one is refused: `full`; not past `most` datagrams (a
/// host's net.unix.max_dgram_qlen this does not fill).
inline void
fill_queue_of(qb::io::endpoint const &to, descriptors &fillers, bool &full, std::size_t most = 4098) {
    full = false;
    for (std::size_t queued = 0; !full && queued < most;) {
        const int filler = fillers.add(::socket(AF_UNIX, SOCK_DGRAM, 0));
        ASSERT_GE(filler, 0) << "errno " << errno;
        for (int i = 0; i < 32 && !full; ++i) {
            if (::sendto(filler, "f", 1, MSG_DONTWAIT, &to.sa_, to.len()) == 1) {
                ++queued;
                continue;
            }
            ASSERT_TRUE(errno == EAGAIN || errno == EWOULDBLOCK) << "a datagram to the peer was refused otherwise, errno " << errno;
            full = true;
        }
    }
}
#endif

/// Sends their destinations refuse, on a server bound to the loopback or to every address. Each destination is
/// published and written ALONE first, so that its own outcome -- dropped and counted, or sent -- and the system error
/// of its refusal are read, and asserted where they are measured; then the four again and a datagram that leaves,
/// through the loop: the server goes on, and the datagram after them leaves (one count over one binding
/// said neither which datagram left nor what refused the others).
inline void
a_server_goes_on_after_sends_their_destinations_refuse(bool every_address) {
    const char *const host = every_address ? "0.0.0.0" : "127.0.0.1";
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, host), 0);
        ASSERT_EQ(server.transport().set_broadcast(false), 0);
        server.start();

        qb::io::transport::udp client;
        ASSERT_NO_FATAL_FAILURE(open_receiver(client));

        struct destination {
            qb::io::endpoint to;
            std::string_view what;
        };
        const destination destinations[] = {
            {qb::io::endpoint().as_in("::1", 9), "another family"},
            {qb::io::endpoint().as_in("127.0.0.1", 0), "a port 0"},
            {qb::io::endpoint().as_in("255.255.255.255", 9), "a broadcast"},
            {qb::io::endpoint{}, "nowhere"}, // a destination never set
        };
        enum : std::size_t { family, port_zero, broadcast, nowhere, count };
        bool        dropped[count] = {};
        int         error[count]   = {};
        std::size_t refused        = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const auto &[to, what] = destinations[i];
            ASSERT_NE(server.publish_to(to, what.data(), what.size()), nullptr) << what;
            const int ret = server.write();
            error[i]      = qb::io::socket::get_last_errno();
            ASSERT_TRUE(ret == qb::io::ErrDatagramDropped || ret == static_cast<int>(what.size()))
                << what << ": neither dropped nor sent -- write() answered " << ret << ", error " << error[i];
            dropped[i] = ret == qb::io::ErrDatagramDropped;
            refused += dropped[i] ? 1u : 0u;
            EXPECT_EQ(server.dropped_writes(), refused) << what << ", error " << error[i];
            EXPECT_EQ(server.pendingWrite(), 0u) << what << ": the datagram stayed queued";
        }
#if defined(__linux__)
        // Measured for the loopback binding (each entry held by a mutant of its own). udp_sendmsg() refuses
        // another family (EAFNOSUPPORT), a port 0 (EINVAL) and no destination (EDESTADDRREQ) before it looks for a
        // route, whatever the binding; the broadcast is refused once a route is found (EACCES), and a server bound to
        // every address on a host with no route to it is answered ENETUNREACH first.
        EXPECT_TRUE(dropped[family]) << "another family was sent";
        EXPECT_EQ(error[family], EAFNOSUPPORT);
        EXPECT_TRUE(dropped[port_zero]) << "a port 0 was sent";
        EXPECT_EQ(error[port_zero], EINVAL);
        EXPECT_TRUE(dropped[broadcast]) << "a broadcast the socket may not send was sent";
        EXPECT_TRUE(error[broadcast] == EACCES || (every_address && error[broadcast] == ENETUNREACH)) << "error " << error[broadcast];
        EXPECT_TRUE(dropped[nowhere]) << "a datagram with no destination was sent";
        EXPECT_EQ(error[nowhere], EDESTADDRREQ);
#elif defined(_WIN32)
        // Measured for the loopback binding: Winsock sends a datagram to a port 0, and refuses the other
        // three -- which error for each is not measured.
        EXPECT_TRUE(dropped[family]) << "another family was sent";
        EXPECT_FALSE(dropped[port_zero]) << "Winsock refused a port 0, error " << error[port_zero];
        EXPECT_TRUE(dropped[broadcast]) << "a broadcast the socket may not send was sent";
        EXPECT_TRUE(dropped[nowhere]) << "a datagram with no destination was sent";
#elif defined(__APPLE__)
        // Measured for both bindings (qb's macOS lane, 2026-12-02), read against XNU's source. udp_output() takes the
        // source of a socket bound to an address as it is: a port 0 is sent, and another family's sockaddr_in6 is read
        // as an IPv4 destination -- its sin6_flowinfo, 0.0.0.0 --, which ip_output() refuses as network zero
        // (EHOSTUNREACH). A socket bound to every address has in_pcbladdr() choose its source first, which refuses
        // another family's length (EINVAL) and a port 0 (EADDRNOTAVAIL). The broadcast depends on the route: EACCES where
        // it reaches an interface that broadcasts (the lane's loopback binding), EHOSTUNREACH where none does or a
        // policy refuses it (its wildcard binding), EADDRNOTAVAIL on an interface that cannot broadcast, and for the
        // wildcard binding ENETUNREACH where no route nor interface reaches it (in_pcbladdr()). No
        // destination is sosend()'s EDESTADDRREQ either way.
        EXPECT_TRUE(dropped[family]) << "another family was sent";
        EXPECT_EQ(error[family], every_address ? EINVAL : EHOSTUNREACH);
        EXPECT_EQ(dropped[port_zero], every_address) << "a port 0, error " << error[port_zero];
        EXPECT_TRUE(!every_address || error[port_zero] == EADDRNOTAVAIL) << "error " << error[port_zero];
        EXPECT_TRUE(dropped[broadcast]) << "a broadcast the socket may not send was sent";
        EXPECT_TRUE(error[broadcast] == EACCES || error[broadcast] == EHOSTUNREACH || error[broadcast] == EADDRNOTAVAIL
                    || (every_address && error[broadcast] == ENETUNREACH))
            << "error " << error[broadcast];
        EXPECT_TRUE(dropped[nowhere]) << "a datagram with no destination was sent";
        EXPECT_EQ(error[nowhere], EDESTADDRREQ);
#endif

        for (const auto &[to, what] : destinations)
            ASSERT_NE(server.publish_to(to, what.data(), what.size()), nullptr) << what;
        ASSERT_NE(server.publish_to(loopback_of(client), "left", 4), nullptr);
        server.ready_to_write();

        EXPECT_TRUE(pump_until([&] { return server.pendingWrite() == 0u || server.disconnected_events > 0; }));
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended on a refused send, reason " << server.disconnect_reason;
        EXPECT_EQ(server.dropped_writes(), 2u * refused) << "the loop did not drop what the writes made alone dropped";
        EXPECT_EQ(read_within(client, 1000ms), 4) << "the datagram after the refused ones never left";
        EXPECT_EQ(std::string_view(client.in().begin(), client.pendingRead()), "left");
    }
    qb::io::async::listener::current.clear();
}

/// The loop, run for the whole of `budget`: what an object had to send has left by then.
inline void
pump_for(std::chrono::milliseconds budget) {
    const auto deadline = steady::now() + budget;
    while (steady::now() < deadline) {
        qb::io::async::run(EVRUN_NOWAIT);
        std::this_thread::sleep_for(1ms);
    }
}

/// The octets ONE datagram of `payload` octets takes in a transport's queue: its record, its payload, its padding.
[[nodiscard]] inline std::size_t
queued_size_of(std::size_t payload) {
    qb::io::transport::udp scratch;
    const std::string      octets(payload, 'q');
    if (scratch.publish_to(qb::io::endpoint().as_in("127.0.0.1", 9), octets.data(), octets.size()) == nullptr)
        return 0;
    return scratch.pendingWrite();
}

/// What `receiver` reads within `budget`: the datagram's octets, or "<nothing>" -- and its input emptied for the next.
[[nodiscard]] inline std::string
datagram_within(qb::io::transport::udp &receiver, std::chrono::milliseconds budget) {
    const int got = read_within(receiver, budget);
    if (got == kNeverReady)
        return "<nothing>";
    std::string out = got < 0 ? std::string("<error>") : std::string(receiver.in().begin(), receiver.pendingRead());
    receiver.in().reset();
    return out;
}

/// The object's socket opened anew on the IPv4 loopback -- the descriptor alone (`transport().close()`): the queue is
/// the transport's, and stays as it is.
template <typename Object>
void
open_again(Object &object) {
    object.transport().close();
    ASSERT_EQ(object.transport().bind_v4(0, "127.0.0.1"), 0);
}

/// An operand the object's own publish refuses WHOLE -- the first append of its record -- queues nothing and sends
/// nothing, whatever refused it. Past `MaxDatagramSize` it is that one datagram's refusal: the object goes on, asks
/// its loop for nothing -- no write pass runs over the queue it left as it was, no `event::eos` is handed for it
/// (both came where a publish asked for writability before it looked at its operands) --, and the datagram published
/// after it arrives alone. Past the write-buffer cap it is the QUEUE's: the object ends, `buffer_overflow`, as it does
/// for a queue already at its cap (it was once dropped in silence, the object connected) -- and started
/// again on a socket opened anew it sends nothing of it. `object` is started, its destination `peer`.
template <typename Object>
void
an_operand_its_publish_refuses_leaves_nothing(Object &object, qb::io::transport::udp &peer) {
    // Nothing of the object's own is under way: the pass a write-only object's start() asked for has run and watches
    // writability no more -- what is counted below is the publish's (waited for by its effect, not for a time).
    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms)) << "the object watches writability with nothing queued";
    const std::size_t writes = object.writes, eos = object.eos_events;
    object << std::string(qb::io::udp::socket::MaxDatagramSize + 1u, 'x');
    EXPECT_EQ(object.pendingWrite(), 0u) << "past MaxDatagramSize: the operand was refused, and a record stayed queued for it";
    EXPECT_FALSE(object.is_writing()) << "a publish that queued nothing watched writability";
    pump_for(100ms);
    EXPECT_EQ(object.writes, writes) << "a write pass ran for a publish that queued nothing";
    EXPECT_EQ(object.eos_events, eos) << "an eos was handed for a publish that queued nothing";
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "past MaxDatagramSize: a datagram left for the refused operand";
    EXPECT_EQ(object.disconnected_events, 0u) << "past MaxDatagramSize: the object ended for one datagram's refusal";
    EXPECT_TRUE(object.is_connected());

    object << std::string_view("ok");
    EXPECT_TRUE(pump_until([&] { return object.pendingWrite() == 0u || object.disconnected_events > 0; }));
    EXPECT_EQ(datagram_within(peer, 1000ms), "ok") << "the datagram published after the one refused for its size";
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram followed the one published";
    EXPECT_EQ(object.dropped_writes(), 0u);
    ASSERT_EQ(object.disconnected_events, 0u);

    const std::size_t cap = object.max_write_buffer_size();
    object.set_max_write_buffer_size(64); // under one record: the queue has room for no datagram at all
    object << std::string_view("capped");
    EXPECT_EQ(object.pendingWrite(), 0u) << "past the write-buffer cap: the operand was refused, and a record stayed queued for it";
    EXPECT_FALSE(object.is_connected()) << "the queue had no room for the datagram published, and the publish did not end the object";
    ASSERT_TRUE(pump_until([&] { return object.disconnected_events > 0; }, 1000ms))
        << "the object never ended: the datagram its queue had no room for was dropped in silence";
    using qb::io::async::event::disconnect_reason;
    EXPECT_EQ(object.disconnection_reason(), static_cast<int>(disconnect_reason::buffer_overflow));
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "past the write-buffer cap: a datagram left for the refused operand";
    object.set_max_write_buffer_size(cap);

    ASSERT_NO_FATAL_FAILURE(open_again(object));
    object.start();
    pump_for(300ms);
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "started again, the object sent what its publish refused";
    object << std::string_view("again");
    EXPECT_TRUE(pump_until([&] { return object.pendingWrite() == 0u || object.disconnected_events > 1; }));
    EXPECT_EQ(datagram_within(peer, 1000ms), "again") << "the object, started again, no longer sends what is published";
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram followed the one published";
    EXPECT_EQ(object.dropped_writes(), 0u);
    EXPECT_EQ(object.disconnected_events, 1u) << "the object ended again";
}

/// A queue that holds two datagrams and has room for no third
/// -- under its cap by eight octets, so the publish is admitted and the TRANSPORT refuses its operand: the object ends,
/// `buffer_overflow`, the queue as it was -- nothing queued for the operand, nothing sent for it, now or when the
/// object is started again, when the two datagrams queued before it leave. Refused in silence, the object stayed
/// connected, and so was every publish after it (red that way, at the end that never comes).
/// `object` is started, its destination `peer`.
template <typename Object>
void
a_datagram_its_queue_has_no_room_for_ends_the_object(Object &object, qb::io::transport::udp &peer) {
    const std::size_t one = queued_size_of(8);
    ASSERT_NE(one, 0u);
    object.set_max_write_buffer_size(2 * one + 8); // two datagrams of eight octets and eight octets more: no third record
    for (int i = 0; i < 2; ++i)
        ASSERT_NE(object.publish_to(loopback_of(peer), "12345678", 8), nullptr);
    ASSERT_EQ(object.pendingWrite(), 2 * one);
    ASSERT_LT(object.pendingWrite(), object.max_write_buffer_size()) << "the queue is AT its cap: another refusal's case";
    ASSERT_TRUE(object.is_connected());
    object << std::string_view("late");
    EXPECT_EQ(object.pendingWrite(), 2 * one) << "the queue is not as it was before the operand it refused";
    EXPECT_FALSE(object.is_connected()) << "the queue had no room for the datagram published, and the publish did not end the object";
    ASSERT_TRUE(pump_until([&] { return object.disconnected_events > 0; }, 1000ms))
        << "the object never ended: the datagram its queue had no room for was dropped in silence";
    using qb::io::async::event::disconnect_reason;
    EXPECT_EQ(object.disconnection_reason(), static_cast<int>(disconnect_reason::buffer_overflow));
    EXPECT_EQ(object.system_error(), 0);
    EXPECT_EQ(object.dropped_writes(), 0u);
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram left as the object ended";

    ASSERT_NO_FATAL_FAILURE(open_again(object));
    object.start();
    static_cast<void>(pump_until([&] { return object.pendingWrite() == 0u; }, 2000ms));
    EXPECT_EQ(datagram_within(peer, 1000ms), "12345678") << "the first datagram queued before the refusal, at the next start";
    EXPECT_EQ(datagram_within(peer, 1000ms), "12345678") << "the second";
    pump_for(300ms);
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram followed them: something of the refused publish";
    EXPECT_EQ(object.disconnected_events, 1u) << "the object ended again";
}

/// The same refusal for a datagram that is ALREADY under construction, in the middle of one expression: it cuts the
/// WHOLE datagram, and the object ends. `object << "abc" << more`: `more` would grow the datagram past the cap --
/// refused, the object ends, and nothing of the datagram is left; a refusal that keeps what its datagram held sends
/// "abc" at the restart, a datagram cut short. Started again, the object sends what it publishes then alone: with no
/// seal the place of "abc" stays across the end and the start, and "hello" goes into it -- the peer reads "abchello"
/// (red there, at that line). And `publish(a, b, c)` whose `b` the queue has no room for: nothing of it -- with no cut
/// "ab" leaves at the restart --, and `c` is refused behind the refusal (the builder's admission: a refusal of this
/// builder refuses the rest; one that went on would read `c`'s refusal, the cut's, and not end the object -- a mutant).
/// An iteration's seal would cut "abc" built in a statement of its own, one iteration being one datagram; a datagram is
/// ONE publish expression: `object << "abc";` is complete at the end of its statement, the refusal of `object << more;`
/// cuts its own datagram alone and ends the object, and "abc" leaves at the restart, alone, before "hello".
/// `publish` is the async base's (`Base`): a datagram object has the transport's too.
/// `object` is started, its destination `peer`.
template <typename Object, typename Base>
void
an_operand_past_the_cap_ends_the_object_and_cuts_its_whole_datagram(Object &object, qb::io::transport::udp &peer) {
    const std::size_t one = queued_size_of(8), cap = object.max_write_buffer_size();
    ASSERT_NE(one, 0u);
    const std::string more(16, 'y'); // with what the datagram holds, past one record of eight octets
    using qb::io::async::event::disconnect_reason;
    const auto ended_then_restarted_sends_what_follows = [&](std::size_t ends, std::string_view kept) {
        EXPECT_FALSE(object.is_connected()) << "the queue had no room for the operand, and the publish did not end the object";
        ASSERT_TRUE(pump_until([&] { return object.disconnected_events >= ends; }, 1000ms)) << "the object never ended";
        EXPECT_EQ(object.disconnection_reason(), static_cast<int>(disconnect_reason::buffer_overflow));
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram left as the object ended";
        ASSERT_NO_FATAL_FAILURE(open_again(object));
        object.start();
        // An expression of its own, which seals at its beginning -- as the end and the start sealed before it: what
        // the refusal left is nothing (the cut) or a complete datagram (`kept`), and "hello" is never glued to it.
        object << std::string_view("hello");
        static_cast<void>(pump_until([&] { return object.pendingWrite() == 0u; }, 2000ms));
        if (!kept.empty()) {
            EXPECT_EQ(datagram_within(peer, 1000ms), kept) << "the datagram complete before the refusal, at the restart";
        }
        EXPECT_EQ(datagram_within(peer, 1000ms), "hello")
            << "the datagram published at the restart is not alone: something of the one the cap cut went with it";
        pump_for(300ms);
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram followed it";
    };

    object.set_max_write_buffer_size(one + 8);
    object << std::string_view("abc") << more;
    EXPECT_EQ(object.pendingWrite(), 0u) << "the operand past the cap left what its datagram held queued: a datagram cut short";
    ASSERT_NO_FATAL_FAILURE(ended_then_restarted_sends_what_follows(1, {}));
    ASSERT_EQ(object.disconnected_events, 1u);

    static_cast<Base &>(object).publish(std::string_view("ab"), more, std::string_view("cd"));
    EXPECT_EQ(object.pendingWrite(), 0u) << "the queue holds something of the publish whose operand passed the cap";
    ASSERT_NO_FATAL_FAILURE(ended_then_restarted_sends_what_follows(2, {}));
    ASSERT_EQ(object.disconnected_events, 2u);

    object << std::string_view("abc"); // complete at the end of its statement
    ASSERT_EQ(object.pendingWrite(), one) << "a datagram of three octets takes the room of one of eight";
    object << more; // a datagram of its own: refused for the cap, cut alone
    EXPECT_EQ(object.pendingWrite(), one) << "the refusal of a statement cut the datagram an earlier statement completed";
    object.set_max_write_buffer_size(cap); // room again, at the restart, for "hello" behind "abc"
    ASSERT_NO_FATAL_FAILURE(ended_then_restarted_sends_what_follows(3, "abc"));
    EXPECT_EQ(object.disconnected_events, 3u);
    EXPECT_EQ(object.dropped_writes(), 0u);
}

/// What `object` sends `peer` once its queue has drained: `expected`, in order, and nothing after them.
template <typename Object>
void
drains_to(Object &object, qb::io::transport::udp &peer, std::vector<std::string> const &expected, char const *what) {
    EXPECT_TRUE(pump_until([&] { return object.pendingWrite() == 0u || object.disconnected_events > 0; })) << what;
    for (auto const &datagram : expected)
        EXPECT_EQ(datagram_within(peer, 1000ms), datagram) << what;
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << what << ": a datagram followed";
}

/// A datagram of an async object is what ONE publish expression appends, and it leaves whole or not at all (Huly
/// QB-1284). Two statements are two datagrams, in one iteration with nothing between them -- under an iteration's
/// seal they read ONE, "ab" --, and one expression is one:
/// `object << "a" << "b"`, `publish("c", "d")`, `publish() << "e" << "f"`. An expression begins and ends with a seal:
/// a raw build after a statement is a datagram of its own, and so is the statement after a raw build (a mutant
/// holds each) -- an iteration's seal glues the three, "xab". `publish("head-", <MaxDatagramSize octets>, "-tail")`
/// cuts its WHOLE datagram: nothing of it leaves -- with no cut "head--tail" left -- and
/// nothing is asked of the loop, though "head-" was taken before the cut (an empty queue, which no end asks for: the
/// mutants of a publish that asks its loop all the same are caught where a datagram nobody asked for is queued --
/// the `publish_to()` pins); the object goes on; `object << <too long> << "y"`, cut at its first operand, the same. The
/// statement after a cut is a datagram of its own and leaves, and `publish()` alone queues an EMPTY datagram (a
/// mutant holds it) -- an iteration's seal would refuse both in the cut's iteration. `object` is
/// started, its destination `peer`, and it watches writability no more; `publish` is the async base's (`Base`).
template <typename Object, typename Base>
void
a_datagram_is_one_publish_expression_whole_or_not_at_all(Object &object, qb::io::transport::udp &peer) {
    const std::string too_long(qb::io::udp::socket::MaxDatagramSize, 'x'); // with "head-", past MaxDatagramSize
    const auto        idle = [&] {
        return pump_until([&] { return !object.is_writing(); }, 2000ms);
    };
    ASSERT_TRUE(idle()) << "the object watches writability with nothing queued";

    object << std::string_view("a");
    object << std::string_view("b");
    EXPECT_EQ(object.pendingWrite(), 2 * queued_size_of(1)) << "two statements of one iteration are one datagram";
    drains_to(object, peer, {"a", "b"}, "two statements");
    ASSERT_TRUE(idle());

    object << std::string_view("a") << std::string_view("b");
    static_cast<Base &>(object).publish(std::string_view("c"), std::string_view("d"));
    static_cast<Base &>(object).publish() << std::string_view("e") << std::string_view("f");
    EXPECT_EQ(object.pendingWrite(), 3 * queued_size_of(2)) << "an expression is not one datagram";
    drains_to(object, peer, {"ab", "cd", "ef"}, "three expressions");
    ASSERT_TRUE(idle());

    object << std::string_view("x");
    object.out() << std::string_view("a"); // a raw build after a statement
    object << std::string_view("b");       // a statement after a raw build
    EXPECT_EQ(object.pendingWrite(), 3 * queued_size_of(1)) << "an expression and a raw build share a datagram";
    drains_to(object, peer, {"x", "a", "b"}, "a statement, a raw build, a statement");
    ASSERT_TRUE(idle());

    const std::size_t writes = object.writes, eos = object.eos_events;
    static_cast<Base &>(object).publish(std::string_view("head-"), too_long, std::string_view("-tail"));
    EXPECT_EQ(object.pendingWrite(), 0u) << "the datagram an operand past MaxDatagramSize belonged to stayed queued";
    EXPECT_FALSE(object.is_writing()) << "a publish whose datagram was cut watched writability for nothing";
    EXPECT_TRUE(object.is_connected()) << "past MaxDatagramSize: the object ended for one datagram's refusal";
    object << std::string(qb::io::udp::socket::MaxDatagramSize + 1u, 'x') << std::string_view("y"); // cut at its first
    EXPECT_EQ(object.pendingWrite(), 0u) << "the operand after a datagram cut at its first began one of its own";
    EXPECT_FALSE(object.is_writing()) << "an expression whose datagram was cut watched writability for nothing";
    pump_for(100ms);
    EXPECT_EQ(object.writes, writes) << "a write pass ran for expressions that queued nothing";
    EXPECT_EQ(object.eos_events, eos) << "an eos was handed for expressions that queued nothing";
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "something of a datagram that was cut left";
    ASSERT_EQ(object.disconnected_events, 0u);

    static_cast<Base &>(object).publish(std::string_view("head-"), too_long);
    object << std::string_view("tail");                       // the statement after a cut, in its iteration
    static_cast<void>(static_cast<Base &>(object).publish()); // alone: an empty datagram
    EXPECT_EQ(object.pendingWrite(), queued_size_of(4) + queued_size_of(0)) << "the statements after a cut, in its iteration, were refused";
    drains_to(object, peer, {"tail", ""}, "the statements after a cut");
    ASSERT_TRUE(idle());

    // Alone on an object that has nothing queued, `publish();` asks the loop for the record it began (the end
    // asks for what its builder took -- a mutant: a record begun that sets nothing).
    static_cast<void>(static_cast<Base &>(object).publish());
    EXPECT_EQ(object.pendingWrite(), queued_size_of(0));
    drains_to(object, peer, {""}, "publish() alone on an idle object");
    EXPECT_EQ(object.dropped_writes(), 0u);
    EXPECT_EQ(object.disconnected_events, 0u);
}

/// How the json that throws is published (`a_json_that_throws_cuts_the_datagram_it_was_appended_to()`).
enum class json_shape {
    alone,          ///< `object << j`, nothing under construction
    after_operands, ///< `object << "ab" << j`, "ab" under construction in the same expression
    in_publish,     ///< `publish("ab", j)`: the throw out of the builder's construction
};

/// What qb's own `qb::json` put throws part-way -- a member whose string is no UTF-8: `{"k":` written, then `dump()`
/// throws (nlohmann's type_error 316) -- cuts the datagram it was appended to, and the exception propagates.
/// (a) With nothing under construction it left a record of no payload and the five octets the put wrote: an EMPTY
/// datagram was sent, then those octets read as a record -- the object spun on them, or ended (red with no cut:
/// `pendingWrite()` 141). (b) With "ab" under construction the record said 144 octets where 143 were queued: "ab" was
/// sent, the queue's beginning moved past its end, and the next write read its record from there (red with no cut, at
/// its first assertion). Now nothing of either leaves, the object goes on, nothing is asked of its loop, and the next
/// publish leaves alone (a mutant holds it: a throw that cuts nothing). (c) The same throw out of `publish("ab", j)`,
/// the builder's construction: the datagram is cut AND sealed -- a raw build after it is taken (an iteration's seal
/// would refuse it until the next seal; a mutant holds it too). Each shape on an object of its own -- with no cut,
/// the first one's leftovers broke the object the second ran on.
/// `object` is started, its destination `peer`. The json is published as `object << j`, the witness that it compiles:
/// MSVC 19.51 read it as ambiguous with pipe.h's free `operator<<(stream &, const pipe<char> &)` -- error C2666 --,
/// a json being, for it, convertible to a pipe, until that operator took its pipe deduced (Huly QB-1284);
/// `publish` is the async base's (`Base`).
template <typename Object, typename Base>
void
a_json_that_throws_cuts_the_datagram_it_was_appended_to(Object &object, qb::io::transport::udp &peer, const json_shape shape) {
    qb::json no_utf8;
    no_utf8["k"] = std::string("\xff");
    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms)) << "the object watches writability with nothing queued";
    const std::size_t writes = object.writes;
    if (shape == json_shape::alone) {
        EXPECT_THROW(object << no_utf8, qb::json::exception) << "the json put did not throw: the case proves nothing";
    } else if (shape == json_shape::after_operands) {
        EXPECT_THROW(object << std::string_view("ab") << no_utf8, qb::json::exception) << "the json put did not throw";
    } else {
        EXPECT_THROW(static_cast<Base &>(object).publish(std::string_view("ab"), no_utf8), qb::json::exception) << "the json put did not throw";
    }
    EXPECT_EQ(object.pendingWrite(), 0u) << "the put that threw left octets queued";
    EXPECT_TRUE(object.is_connected());
    if (shape == json_shape::in_publish) {
        object.out() << std::string_view("x"); // a raw build after the builder that unwound
        EXPECT_EQ(object.pendingWrite(), queued_size_of(1)) << "the builder that unwound left its datagram unsealed: the raw build was refused";
    }
    pump_for(100ms);
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "something left for the datagram the throw cut";
    EXPECT_EQ(object.writes, writes) << "a write pass ran for an expression the throw cut";
    EXPECT_EQ(object.dropped_writes(), 0u);
    ASSERT_EQ(object.disconnected_events, 0u) << "the object ended on what the throw left";
    object << std::string_view("ok");
    if (shape == json_shape::in_publish)
        drains_to(object, peer, {"x", "ok"}, "the raw build, then the statement after the throw");
    else
        drains_to(object, peer, {"ok"}, "the statement after the throw");
    EXPECT_EQ(object.disconnected_events, 0u);
}

/// A datagram built before its object ENDS is sealed with the end, and one built before it STARTS with the start: what
/// follows begins a datagram of its own (Huly QB-1284). Through the RAW transport (`out() <<
/// x`) on both sides: a publish expression seals at its beginning and at its end, and would hide the seal
/// of the end or of the start between two of them.
/// The end: "abc" built, the object ended, then -- in the
/// same iteration -- "def" built and written. The start: a stopped object builds "abc", is started, and builds "def"
/// in the same iteration. With no seal both read "abcdef" (red there); four mutants hold it. `object` is started, its
/// destination `peer`.
template <typename Object>
void
a_datagram_built_before_its_object_ends_or_starts_is_sealed_there(Object &object, qb::io::transport::udp &peer) {
    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms)) << "the object watches writability with nothing queued";
    object.out() << std::string_view("abc");
    object.end_now();
    ASSERT_EQ(object.disconnected_events, 1u);
    ASSERT_NO_FATAL_FAILURE(open_again(object));
    object.out() << std::string_view("def"); // the raw transport, in the iteration of the end
    EXPECT_EQ(object.pendingWrite(), 2 * queued_size_of(3)) << "what was appended after the end went into the datagram begun before it";
    EXPECT_EQ(object.write(), 3);
    EXPECT_EQ(object.write(), 3);
    EXPECT_EQ(datagram_within(peer, 1000ms), "abc") << "the datagram built before the end";
    EXPECT_EQ(datagram_within(peer, 1000ms), "def") << "the datagram appended after the end";
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>");

    object.start();
    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms));
    object.stop();
    object.out() << std::string_view("abc");
    object.start();
    object.out() << std::string_view("def"); // the iteration of the start
    EXPECT_EQ(object.pendingWrite(), 2 * queued_size_of(3)) << "what was built after the start went into the datagram begun before it";
    EXPECT_TRUE(pump_until([&] { return object.pendingWrite() == 0u || object.disconnected_events > 1; }));
    EXPECT_EQ(datagram_within(peer, 1000ms), "abc") << "the datagram built before the start";
    EXPECT_EQ(datagram_within(peer, 1000ms), "def") << "the datagram published after the start";
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>");
    EXPECT_EQ(object.dropped_writes(), 0u);
    EXPECT_EQ(object.disconnected_events, 1u);
}

/// `publish()` with no operand where the record it would begin passes the write-buffer cap: the cap's refusal -- the
/// object ends (`buffer_overflow`), as for a queue at its cap -- and no record is begun. It began one up to a header
/// past the cap, and what the caller appended to it was refused in silence (red there); three mutants hold it:
/// `out()` that begins past the cap, and two publishes that do not end their object. `object` is started, its
/// destination `peer`; `publish` is the async base's (`Base`).
template <typename Object, typename Base>
void
a_publish_with_no_operand_at_the_caps_edge_ends_the_object(Object &object, qb::io::transport::udp &peer) {
    const std::size_t one = queued_size_of(8), none = queued_size_of(0);
    ASSERT_NE(one, 0u);
    ASSERT_NE(none, 0u);
    const std::size_t cap = object.max_write_buffer_size();
    object.set_max_write_buffer_size(one + none - 8); // one datagram, and no room for a record of no payload after it
    ASSERT_NE(object.publish_to(loopback_of(peer), "12345678", 8), nullptr);
    ASSERT_LT(object.pendingWrite(), object.max_write_buffer_size()) << "the queue is AT its cap: another refusal's case";
    static_cast<void>(static_cast<Base &>(object).publish());
    EXPECT_EQ(object.pendingWrite(), one) << "publish() with no operand began a record past the write-buffer cap";
    EXPECT_FALSE(object.is_connected()) << "the record publish() would begin passed the cap, and the object goes on";
    ASSERT_TRUE(pump_until([&] { return object.disconnected_events > 0; }, 1000ms)) << "the object never ended";
    using qb::io::async::event::disconnect_reason;
    EXPECT_EQ(object.disconnection_reason(), static_cast<int>(disconnect_reason::buffer_overflow));
    object.set_max_write_buffer_size(cap);

    ASSERT_NO_FATAL_FAILURE(open_again(object));
    object.start();
    static_cast<void>(pump_until([&] { return object.pendingWrite() == 0u; }, 2000ms));
    EXPECT_EQ(datagram_within(peer, 1000ms), "12345678") << "what was queued before the refusal, at the next start";
    pump_for(300ms);
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram followed it: the record publish() began";
    EXPECT_EQ(object.disconnected_events, 1u);
}

/// 700 statements `object << <100 octets>` in ONE iteration -- an actor's events of one core
/// pass, a loop in a handler -- are 700 datagrams of 100 octets (Huly QB-1284). Under an iteration's seal they were
/// ONE datagram, its iteration's: the 656th passed `MaxDatagramSize` and cut the 655 before it, the sentinel
/// refused the 44 after -- the peer read NOTHING, nothing counted, the object connected, and an `event::eos` was handed
/// for a queue nothing had left (red there). With no seal ONE datagram of 65 500 octets left, messages 1
/// to 655 glued, the 45 after it refused one by one. The peer reads while the loop writes -- a pass at a time
/// --, so that its socket's buffer drops none. `object` is started, its destination `peer`, and it watches writability
/// no more.
template <typename Object>
void
seven_hundred_statements_are_seven_hundred_datagrams(Object &object, qb::io::transport::udp &peer) {
    constexpr std::size_t kMessages = 700;
    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms)) << "the object watches writability with nothing queued";
    const std::size_t writes = object.writes, eos = object.eos_events;
    const std::string message(100, 'm');
    for (std::size_t i = 0; i < kMessages; ++i)
        object << message;
    EXPECT_EQ(object.pendingWrite(), kMessages * queued_size_of(message.size())) << "700 statements are not 700 datagrams";
    EXPECT_TRUE(object.is_connected());
    std::size_t whole = 0, other = 0;
    const auto  deadline = steady::now() + 20s;
    while (steady::now() < deadline && (object.pendingWrite() != 0u || whole + other < kMessages)) {
        qb::io::async::run(EVRUN_NOWAIT);
        while (qb::io::socket::handle_read_ready(peer.transport().native_handle(), 1ms) > 0) {
            const int got = peer.read();
            if (got == static_cast<int>(message.size()) && std::string_view(peer.in().begin(), peer.pendingRead()) == message)
                ++whole;
            else
                ++other;
            peer.in().reset();
        }
        if (object.disconnected_events > 0)
            break;
    }
    EXPECT_EQ(whole, kMessages) << "the datagrams of 100 octets the peer read";
    EXPECT_EQ(other, 0u) << "the peer read datagrams that were not one message each";
    pump_for(50ms);
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>");
    EXPECT_EQ(object.writes, writes + kMessages) << "not one write a datagram";
    EXPECT_EQ(object.eos_events, eos + 1u) << "one eos, for the queue the 700 datagrams emptied";
    EXPECT_EQ(object.dropped_writes(), 0u);
    EXPECT_EQ(object.disconnected_events, 0u);
}

/// What an exception unwinds leaves nothing (Huly QB-1284): `object << "ab" << f()` with `f()` throwing --
/// "ab" appended, then the operand's evaluation throws, and the expression's datagram is cut as it unwinds -- and a
/// builder held by name, `auto &&d = publish(); d << "cd"; d << "ef";`, whose scope a throw ends: nothing of either
/// leaves, nothing is asked of the loop (an iteration's seal kept both for the next write pass: red there; a mutant
/// too: an end by unwinding that cuts nothing). The same builder whose scope ends well is ONE datagram, "ghij". Last,
/// an expression that throws AFTER an operand refused for the write-buffer cap still ends the object -- the cap ends it
/// for every operand (under an iteration's seal the refusal itself ended it: green there; a mutant: an end by
/// unwinding that ends nothing). `object` is started, its destination `peer`; `publish` is the async base's (`Base`).
template <typename Object, typename Base>
void
an_expression_that_unwinds_leaves_nothing(Object &object, qb::io::transport::udp &peer) {
    const auto throws = []() -> std::string_view {
        throw std::runtime_error("an operand's evaluation threw");
    };
    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms)) << "the object watches writability with nothing queued";
    const std::size_t writes = object.writes;
    EXPECT_THROW(object << std::string_view("ab") << throws(), std::runtime_error);
    EXPECT_EQ(object.pendingWrite(), 0u) << "the expression an exception unwound left what it had appended";
    EXPECT_THROW(
        [&] {
            auto &&datagram = static_cast<Base &>(object).publish();
            datagram << std::string_view("cd");
            datagram << std::string_view("ef");
            throw std::runtime_error("the scope of the builder's name unwound");
        }(),
        std::runtime_error);
    EXPECT_EQ(object.pendingWrite(), 0u) << "the builder whose scope an exception unwound left what it had appended";
    EXPECT_FALSE(object.is_writing()) << "an expression that left nothing watched writability";
    pump_for(100ms);
    EXPECT_EQ(object.writes, writes) << "a write pass ran for expressions that left nothing";
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "something an exception unwound left";
    {
        auto &&datagram = static_cast<Base &>(object).publish();
        datagram << std::string_view("gh");
        datagram << std::string_view("ij");
    }
    EXPECT_EQ(object.pendingWrite(), queued_size_of(4)) << "a builder held by name is not one datagram";
    drains_to(object, peer, {"ghij"}, "a builder held by name");
    ASSERT_EQ(object.disconnected_events, 0u);

    object.set_max_write_buffer_size(queued_size_of(8)); // no room for 64 octets
    EXPECT_THROW(object << std::string(64, 'z') << throws(), std::runtime_error);
    EXPECT_EQ(object.pendingWrite(), 0u);
    EXPECT_FALSE(object.is_connected()) << "an operand refused for the cap ended nothing: an operand after it threw";
    ASSERT_TRUE(pump_until([&] { return object.disconnected_events > 0; }, 1000ms)) << "the object never ended";
    EXPECT_EQ(object.disconnection_reason(), static_cast<int>(qb::io::async::event::disconnect_reason::buffer_overflow));
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>");
}

/// An operand CHAINED to a publish that the write-buffer cap refuses ends the object, as the first one
/// does -- `publish() << x`, the record `publish()` began and `x` past the cap: appended through the raw proxy, `x`
/// was refused in silence -- the object stayed connected, and the record's write pass ran over the cut, an
/// `event::eos` for nothing (red there; two mutants, a builder that drops the transport's answer for the cap among
/// them). And an expression whose datagram is cut asks NOTHING of its loop: `object << "Response to: " << <too
/// long> << '\n'` -- under an iteration's seal three publishes, the first asking for writability: a write pass
/// and an `eos` for nothing (red there; the cut leaves an empty queue, which no end asks for: the mutants of a publish
/// that asks its loop all the same have the `publish_to()` pins for witnesses). `object` is started, its destination
/// `peer`; `publish` is the async base's (`Base`).
template <typename Object, typename Base>
void
a_chained_operand_is_admitted_as_the_first(Object &object, qb::io::transport::udp &peer) {
    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms)) << "the object watches writability with nothing queued";
    const std::size_t writes = object.writes, eos = object.eos_events;
    object << std::string_view("Response to: ") << std::string(qb::io::udp::socket::MaxDatagramSize, 't') << '\n';
    EXPECT_EQ(object.pendingWrite(), 0u) << "something of the expression whose text was too long stayed queued";
    EXPECT_FALSE(object.is_writing()) << "an expression whose datagram was cut watched writability";
    pump_for(100ms);
    EXPECT_EQ(object.writes, writes) << "a write pass ran for an expression whose datagram was cut";
    EXPECT_EQ(object.eos_events, eos) << "an eos was handed for an expression whose datagram was cut";
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>");
    ASSERT_TRUE(object.is_connected()) << "past MaxDatagramSize: the object ended for one datagram's refusal";

    object.set_max_write_buffer_size(queued_size_of(0) + 8); // the record publish() begins, and no room for 16 octets
    static_cast<Base &>(object).publish() << std::string(16, 'p');
    EXPECT_EQ(object.pendingWrite(), 0u) << "the record publish() began, or what was chained to it, stayed queued";
    EXPECT_FALSE(object.is_connected()) << "an operand chained to publish() past the cap did not end the object";
    ASSERT_TRUE(pump_until([&] { return object.disconnected_events > 0; }, 1000ms)) << "the object never ended";
    EXPECT_EQ(object.disconnection_reason(), static_cast<int>(qb::io::async::event::disconnect_reason::buffer_overflow));
    EXPECT_EQ(object.eos_events, eos) << "an eos was handed for an expression whose datagram was cut";
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>");
}

/// Two TIMERS of one iteration publish to one destination -- A a status, B a json that
/// throws (a string that is no UTF-8) -- and A's status leaves whole: B's throw cuts B's datagram alone (Huly
/// QB-1284). Under an iteration's seal they are one datagram: B's throw cuts A's status with it, or -- B first --
/// its cut refuses A (red there, either order). The two timers are armed for the same time and the loop is run
/// once both are due; that they fired in one iteration is asserted, not assumed. `object` is started, its destination
/// `peer`.
template <typename Object>
void
two_timers_of_one_iteration_publish_two_datagrams(Object &object, qb::io::transport::udp &peer) {
    qb::json no_utf8;
    no_utf8["k"] = std::string("\xff");
    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms)) << "the object watches writability with nothing queued";
    unsigned int iterations[2] = {0, 0};
    bool         ran[2]        = {false, false};
    bool         threw         = false;
    qb::io::async::callback(
        [&] {
            iterations[0] = qb::io::async::listener::current.loop().iteration();
            ran[0]        = true;
            object << std::string_view("status");
        },
        5ms);
    qb::io::async::callback(
        [&] {
            iterations[1] = qb::io::async::listener::current.loop().iteration();
            ran[1]        = true;
            try {
                object << no_utf8;
            } catch (qb::json::exception const &) {
                threw = true;
            }
        },
        5ms);
    std::this_thread::sleep_for(30ms); // both due before the loop runs
    ASSERT_TRUE(pump_until([&] { return ran[0] && ran[1]; }, 2000ms)) << "the timers never fired";
    ASSERT_TRUE(threw) << "the json put did not throw: the case proves nothing";
    ASSERT_EQ(iterations[0], iterations[1]) << "the two timers fired in two iterations: the case proves nothing";
    drains_to(object, peer, {"status"}, "A's status, B's json cut");
    EXPECT_EQ(object.disconnected_events, 0u);
}

/// What is published to an object that IS ENDING -- `disconnect()` asked, its teardown still to come -- and to one
/// that HAS ENDED is refused, and queues nothing: started again on a socket opened anew, the object sends nothing of
/// it, and serves as before. `object << x`, `publish();` alone and `publish() << x` alike: the record `publish()` with
/// no operand would begin passes the admission an operand passes (the builder's begin constructor; without
/// it `publish();` alone begins a record on the ending object, an EMPTY datagram at the restart -- a mutant), and
/// so does the operand chained to it: `x` appended to the raw output a refused `publish()` returned, with no
/// admission, was a record queued on the ending object, sent at its restart (red there; a mutant holds it).
/// `object` is started, its destination `peer`; `publish` is the async base's (`Base`).
template <typename Object, typename Base>
void
an_object_that_ends_queues_nothing_for_what_is_published_to_it(Object &object, qb::io::transport::udp &peer) {
    object.disconnect();
    object << std::string_view("late");
    EXPECT_EQ(object.pendingWrite(), 0u) << "published to an object that is ending: refused, yet a record was queued";
    static_cast<void>(static_cast<Base &>(object).publish());
    EXPECT_EQ(object.pendingWrite(), 0u) << "publish() with no operand began a record on an object that is ending";
    static_cast<Base &>(object).publish() << std::string_view("late");
    EXPECT_EQ(object.pendingWrite(), 0u) << "publish() << x queued a record on an object that is ending";
    ASSERT_TRUE(pump_until([&] { return object.disconnected_events > 0; })) << "the object never ended";
    object << std::string_view("later");
    EXPECT_EQ(object.pendingWrite(), 0u) << "published to an object that has ended: refused, yet a record was queued";
    static_cast<void>(static_cast<Base &>(object).publish());
    EXPECT_EQ(object.pendingWrite(), 0u) << "publish() with no operand began a record on an object that has ended";
    static_cast<Base &>(object).publish() << std::string_view("later");
    EXPECT_EQ(object.pendingWrite(), 0u) << "publish() << x queued a record on an object that has ended";

    ASSERT_NO_FATAL_FAILURE(open_again(object));
    object.start();
    pump_for(300ms);
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "started again, the object sent what its publish refused";
    EXPECT_EQ(object.disconnected_events, 1u) << "the object ended again";

    object << std::string_view("ok");
    EXPECT_TRUE(pump_until([&] { return object.pendingWrite() == 0u || object.disconnected_events > 1; }));
    EXPECT_EQ(datagram_within(peer, 1000ms), "ok") << "the object, started again, no longer sends what is published";
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram followed the one published";
}

/// The publish that finds the queue at its write-buffer cap is refused -- the object ends for it, `buffer_overflow`
/// -- and queues nothing: started again on a socket opened anew, the object sends what was queued before the refusal
/// and nothing after it. `object` is started, its destination `peer`. What fills the queue is queued WHOLE
/// (`publish_to()`), so that no datagram is under construction when the refusal comes: `out()` begins none while one
/// is -- filled by `object << x`, the queue's last datagram was what the refusal's `out()` named, and the case missed
/// the defect. Then `publish();` with no operand at the cap: the same refusal, the object ends and no record is begun
/// (the builder's begin constructor; the edge's test would refuse it the same: a pin).
/// `publish` is the async base's (`Base`).
template <typename Object, typename Base>
void
an_object_at_its_cap_queues_nothing_for_the_publish_that_ends_it(Object &object, qb::io::transport::udp &peer) {
    const std::size_t one = queued_size_of(8);
    ASSERT_NE(one, 0u);
    object.set_max_write_buffer_size(one); // one datagram of eight octets fills the queue
    ASSERT_NE(object.publish_to(loopback_of(peer), "12345678", 8), nullptr);
    ASSERT_EQ(object.pendingWrite(), one);
    ASSERT_TRUE(object.is_connected());
    object << std::string_view("late");
    EXPECT_EQ(object.pendingWrite(), one) << "the publish the cap refused left a record queued, past the cap";
    EXPECT_FALSE(object.is_connected()) << "the queue was at its cap: the publish did not end the object";
    ASSERT_TRUE(pump_until([&] { return object.disconnected_events > 0; })) << "the object never ended";
    using qb::io::async::event::disconnect_reason;
    EXPECT_EQ(object.disconnection_reason(), static_cast<int>(disconnect_reason::buffer_overflow));

    ASSERT_NO_FATAL_FAILURE(open_again(object));
    object.start();
    static_cast<void>(pump_until([&] { return object.pendingWrite() == 0u; }, 2000ms));
    EXPECT_EQ(datagram_within(peer, 1000ms), "12345678") << "what was queued before the refusal, at the next start";
    pump_for(300ms);
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram followed it: the record of the refused publish";
    EXPECT_EQ(object.disconnected_events, 1u) << "the object ended again";

    ASSERT_NE(object.publish_to(loopback_of(peer), "12345678", 8), nullptr); // the queue at its cap again
    ASSERT_EQ(object.pendingWrite(), one);
    static_cast<void>(static_cast<Base &>(object).publish());
    EXPECT_EQ(object.pendingWrite(), one) << "publish() with no operand began a record at the cap";
    EXPECT_FALSE(object.is_connected()) << "the queue was at its cap: publish() with no operand did not end the object";
    ASSERT_TRUE(pump_until([&] { return object.disconnected_events > 1; })) << "the object never ended";
    EXPECT_EQ(object.disconnection_reason(), static_cast<int>(disconnect_reason::buffer_overflow));
}

/// `later()` of the case below: asleep until `writer`'s queue has drained -- a millisecond at a time, a second at most
/// (a fixed 30 ms trusted the host to run two write passes in them) --, then what it holds queued, and
/// "tail".
inline qb::io::async::task<std::string_view>
later(OutputOnly *writer, std::size_t *queued_when_resumed) {
    for (int i = 0; i < 1000 && writer->pendingWrite() != 0u; ++i)
        co_await qb::io::async::sleep(1ms);
    *queued_when_resumed = writer->pendingWrite();
    co_return std::string_view("tail");
}

/// A write-only object started on the IPv4 loopback, its destination a receiver of its own, handed to `body(writer,
/// peer)`; what a body left suspended is destroyed before the writer, and the thread's loop cleared after. The whole of
/// a case run under EXPECT_DEBUG_DEATH: in a build without NDEBUG the child that runs it must die on the builder's
/// check.
template <typename Body>
void
on_a_write_only_object(Body &&body) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        body(writer, peer);
        qb::io::async::listener::current.reset_coro_scheduler(); // a frame a failure left suspended, before the writer
    }
    qb::io::async::listener::current.clear();
}

/// What the builder's check prints, in a build without NDEBUG, when an expression was held across a pass of its
/// loop: the death tests' pattern -- plain words, which gtest's simple regular expression on Windows reads too.
inline constexpr char const *kHeldAcrossAPass = "held across a pass of its loop"; // `inline`: a part's cases may not name it

/// A publish expression that holds a `co_await` keeps its builder alive across the suspension -- what
/// the texts forbid, and name: the datagram may be split where the loop ran. What its builder took must still LEAVE.
/// A coroutine on the write-only object publishes `writer << "first-long-message";`, then `writer << "head:" <<
/// co_await later();`: during the suspension the write passes send the first datagram and "head:" (`write()` seals at
/// its top) and the queue drains -- the watcher watches nothing, an `event::eos` is handed --; resumed, "tail" begins a
/// record SMALLER than the first one. An end that asks for writability only for a queue larger than at its
/// construction leaves "tail" queued, with no writability nor eos, for ever on an object that only writes (red
/// there). The end asks for what its builder took. That the queue had drained when the coroutine resumed
/// is asserted, not assumed -- under a mutant whose take sets nothing, nothing asks for the first datagram and the
/// assertion refuses the case: that mutant's own witnesses are the shared bodies' drains. In a build without NDEBUG the
/// builder's check stops the program at the resumed operand (the case is a death test there). `writer` is
/// started, its destination `peer`.
inline void
an_expression_split_at_a_co_await_leaves_what_it_took(OutputOnly &writer, qb::io::transport::udp &peer) {
    ASSERT_TRUE(pump_until([&] { return !writer.is_writing(); }, 2000ms)) << "the writer watches writability with nothing queued";
    std::size_t queued_when_resumed = 1;
    bool        done                = false;
    qb::io::async::coro_scheduler().spawn([&writer, &queued_when_resumed, &done]() -> qb::io::async::task<void> {
        writer << std::string_view("first-long-message");
        writer << std::string_view("head:") << co_await later(&writer, &queued_when_resumed);
        done = true;
    });
    ASSERT_TRUE(pump_until([&] { return done; }, 5000ms)) << "the coroutine never ended";
    ASSERT_EQ(queued_when_resumed, 0u) << "the queue had not drained when the coroutine resumed: the case proves nothing";
    pump_for(300ms);
    EXPECT_EQ(writer.pendingWrite(), 0u) << "what the expression took after its co_await stayed queued: nothing asked for it";
    EXPECT_EQ(datagram_within(peer, 1000ms), "first-long-message");
    EXPECT_EQ(datagram_within(peer, 1000ms), "head:") << "the head of the expression, which the write pass sealed and sent";
    EXPECT_EQ(datagram_within(peer, 1000ms), "tail") << "the tail of the expression never left";
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram followed";
    EXPECT_EQ(writer.disconnected_events, 0u);
}

/// A `pipe<char>` operand goes into the ONE datagram of its expression, wherever it stands. pipe.h's
/// free `operator<<(stream &, Pipe const &)` was chosen for a CONST pipe that came first -- it binds the object as it
/// is, where the object's own `operator<<`, a member of its async base, binds it through a derived-to-base conversion
/// -- and it published the pipe as an expression of its own: `object << body << "-end"` was two datagrams, "body" and
/// "-end" (red where that free operator takes it, at the first shape). The free operator never takes an async io
/// object (a mutant holds it). Second: the builder's own `<<`, alone viable for the prvalue. A const pipe third has
/// its case below, with the shapes once ambiguous with the free operator. `object` is started, its destination `peer`.
template <typename Object>
void
a_const_pipe_operand_goes_into_the_one_datagram(Object &object, qb::io::transport::udp &peer) {
    qb::allocator::pipe<char> pipe;
    pipe << std::string_view("body");
    const auto &body = pipe;
    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms)) << "the object watches writability with nothing queued";
    object << body << std::string_view("-end");
    EXPECT_EQ(object.pendingWrite(), queued_size_of(8)) << "a const pipe first: its expression is not one datagram";
    drains_to(object, peer, {"body-end"}, "a const pipe first");
    object << std::string_view("head-") << body;
    EXPECT_EQ(object.pendingWrite(), queued_size_of(9)) << "a const pipe second: its expression is not one datagram";
    drains_to(object, peer, {"head-body"}, "a const pipe second");
    EXPECT_EQ(object.disconnected_events, 0u);
}

/// The shapes no build compiled while the free operator took an async io object -- the BUILD witness, each line marked
/// ambiguous there: a NON-CONST pipe and a pipe RVALUE first -- the object's `operator<<` better for the pipe, pipe.h's
/// free one for the object --, and a CONST pipe third, `builder& << pipe` -- the free operator, its stream deduced as
/// the builder, is as good a template as the builder's own, and g++ 14 read the call as ambiguous (a mutant holds it).
/// The free operator never takes an async io object, and the builder takes a const pipe by a non-template `<<`: each is
/// the one datagram. A non-const pipe and an rvalue third, which the builder's template binds better, compiled already.
template <typename Object>
void
a_pipe_operand_once_ambiguous_goes_into_the_one_datagram(Object &object, qb::io::transport::udp &peer) {
    qb::allocator::pipe<char> pipe;
    pipe << std::string_view("body");
    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms)) << "the object watches writability with nothing queued";
    object << pipe << std::string_view("-end");                                      // once ambiguous with the free <<
    object << qb::allocator::pipe<char>(pipe) << std::string_view("-moved");         // once ambiguous with the free <<
    object << std::string_view("a") << std::string_view("-") << std::as_const(pipe); // once ambiguous with the free <<
    object << std::string_view("b") << std::string_view("-") << pipe;
    object << std::string_view("c") << std::string_view("-") << qb::allocator::pipe<char>(pipe);
    EXPECT_EQ(object.pendingWrite(), queued_size_of(8) + queued_size_of(10) + 3 * queued_size_of(6)) << "an expression is not one datagram";
    drains_to(object, peer, {"body-end", "body-moved", "a-body", "b-body", "c-body"}, "the pipes once ambiguous");
    EXPECT_EQ(object.disconnected_events, 0u);
}

/// The admission refusing a LATER operand of an expression cuts what the expression took before it --
/// whole or not at all. (a) The queue reaches its write-buffer cap EXACTLY at an operand: `object << <eight octets> <<
/// "b"`, the cap one datagram of eight octets -- the eight are taken (its record, payload and padding equal the cap,
/// not past it), then "b" meets a queue AT the cap: refused, the object ends (`buffer_overflow`), and the eight octets
/// go with the cut. (b) An operand's EVALUATION ends the object: `object << "ab" << (object.disconnect(), "c")` -- "c"
/// is refused, and "ab" goes with the cut. Neither expression asks for writability, and started again the object
/// sends what is published then, alone (a mutant that cuts nothing left "aaaaaaaa" and "ab" queued, sent at the
/// restart). Every earlier refusal by the admission met a builder that had taken nothing, so the cut cut nothing. (c)
/// The refusal of (a) where the cut leaves a datagram nobody asked for: `publish_to()` queues "p" first -- it asks
/// nothing --, the cap is "p" and the eight octets: nothing of the expression stays queued, and nothing is asked for
/// "p" (a mutant: a refusal that keeps what was taken asks for it; an end asks nothing of an EMPTY
/// queue, which (a) and (b) leave -- that mutant's witness is (c) alone). `object` is started, its destination `peer`.
template <typename Object>
void
an_operand_the_admission_refuses_cuts_what_its_expression_took(Object &object, qb::io::transport::udp &peer) {
    using qb::io::async::event::disconnect_reason;
    const std::size_t one = queued_size_of(8), cap = object.max_write_buffer_size();
    ASSERT_NE(one, 0u);
    const auto ended_then_restarted_sends_what_follows_alone = [&](std::size_t ends, disconnect_reason reason) {
        ASSERT_TRUE(pump_until([&] { return object.disconnected_events >= ends; }, 1000ms)) << "the object never ended";
        EXPECT_EQ(object.disconnection_reason(), static_cast<int>(reason));
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram left as the object ended";
        ASSERT_NO_FATAL_FAILURE(open_again(object));
        object.start();
        object << std::string_view("hello");
        static_cast<void>(pump_until([&] { return object.pendingWrite() == 0u; }, 2000ms));
        EXPECT_EQ(datagram_within(peer, 1000ms), "hello")
            << "the datagram published at the restart is not alone: what the cut expression took left";
        pump_for(300ms);
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram followed it";
    };

    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms)) << "the object watches writability with nothing queued";
    object.set_max_write_buffer_size(one);
    object << std::string(8, 'a') << std::string_view("b");
    EXPECT_EQ(object.pendingWrite(), 0u) << "the operand the cap refused left what its expression took queued";
    EXPECT_FALSE(object.is_writing()) << "an expression whose datagram was cut watched writability";
    EXPECT_FALSE(object.is_connected()) << "the queue was at its cap for an operand: the expression did not end the object";
    object.set_max_write_buffer_size(cap);
    ASSERT_NO_FATAL_FAILURE(ended_then_restarted_sends_what_follows_alone(1, disconnect_reason::buffer_overflow));

    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms)) << "the object watches writability with nothing queued";
    object << std::string_view("ab") << (object.disconnect(), std::string_view("c"));
    EXPECT_EQ(object.pendingWrite(), 0u) << "the operand refused once the object was ending left what its expression took queued";
    EXPECT_FALSE(object.is_writing()) << "an expression whose datagram was cut watched writability";
    ASSERT_NO_FATAL_FAILURE(ended_then_restarted_sends_what_follows_alone(2, disconnect_reason::user_initiated));
    EXPECT_EQ(object.disconnected_events, 2u);

    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms)) << "the object watches writability with nothing queued";
    ASSERT_NE(object.publish_to(loopback_of(peer), "p", 1), nullptr);
    object.set_max_write_buffer_size(queued_size_of(1) + one);
    object << std::string(8, 'a') << std::string_view("b");
    EXPECT_EQ(object.pendingWrite(), queued_size_of(1)) << "the operand the cap refused left what its expression took queued";
    EXPECT_FALSE(object.is_writing()) << "an expression whose datagram was cut asked writability for a datagram it never took";
    EXPECT_FALSE(object.is_connected()) << "the queue was at its cap for an operand: the expression did not end the object";
    object.set_max_write_buffer_size(cap);
    ASSERT_TRUE(pump_until([&] { return object.disconnected_events >= 3; }, 1000ms)) << "the object never ended";
    EXPECT_EQ(object.disconnection_reason(), static_cast<int>(disconnect_reason::buffer_overflow));
    EXPECT_EQ(object.disconnected_events, 3u);
    EXPECT_EQ(object.dropped_writes(), 0u);
}

/// An expression -- or a builder held by name -- whose object BEGINS TO END after the builder took its
/// operand asks the loop for nothing: `(object << "x", object.disconnect());` ends its builder after the disconnect,
/// and so does the scope `{ auto &&d = publish(); d << "y"; object.disconnect(); }`. An end that asks writability
/// for any queue larger than at its construction asks it there, and `output<>`'s writability STARTS its watcher, which
/// drops the end's event: on a socket that reports no writability the object never ends (the Linux case
/// below). Here the object is asked nothing (a mutant: the end asks of an object that is ending), and it ends; what
/// the builder took is complete -- nothing refused it -- and leaves when the object is started again, before what
/// follows. Last, the BEGINNING of an expression on an object that is ending: its seal completes a raw build, and asks
/// nothing for it either (a mutant: the construction's ask that does not look; green where it asks nothing at all
/// -- a coverage run found that branch never taken). And the end BY UNWINDING of an
/// expression that kept what a seal not its own completed asks nothing of an object that is ending either (a
/// mutant holds it; a coverage run found that branch never taken). `object` is started, its destination
/// `peer`; `publish` is the async base's (`Base`).
template <typename Object, typename Base>
void
an_object_that_begins_to_end_in_an_expression_is_asked_nothing(Object &object, qb::io::transport::udp &peer) {
    const auto ended_then_restarted_sends = [&](std::size_t ends, std::string_view kept) {
        ASSERT_TRUE(pump_until([&] { return object.disconnected_events >= ends; }, 1000ms)) << "the object never ended";
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram left as the object ended";
        ASSERT_NO_FATAL_FAILURE(open_again(object));
        object.start();
        object << std::string_view("hello");
        static_cast<void>(pump_until([&] { return object.pendingWrite() == 0u; }, 2000ms));
        EXPECT_EQ(datagram_within(peer, 1000ms), kept) << "what the builder took before the object began to end, at the restart";
        EXPECT_EQ(datagram_within(peer, 1000ms), "hello");
        pump_for(300ms);
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram followed it";
    };

    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms)) << "the object watches writability with nothing queued";
    (object << std::string_view("x"), object.disconnect());
    EXPECT_EQ(object.pendingWrite(), queued_size_of(1));
    EXPECT_FALSE(object.is_writing()) << "the end of an expression asked writability of an object that was ending";
    ASSERT_NO_FATAL_FAILURE(ended_then_restarted_sends(1, "x"));

    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms)) << "the object watches writability with nothing queued";
    {
        auto &&datagram = static_cast<Base &>(object).publish();
        datagram << std::string_view("y");
        object.disconnect();
    }
    EXPECT_EQ(object.pendingWrite(), queued_size_of(1));
    EXPECT_FALSE(object.is_writing()) << "the end of a builder held by name asked writability of an object that was ending";
    ASSERT_NO_FATAL_FAILURE(ended_then_restarted_sends(2, "y"));

    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms)) << "the object watches writability with nothing queued";
    object.out() << std::string_view("z"); // a raw build, left open
    object.disconnect();
    object << std::string_view("late"); // its beginning completes "z"; itself refused: the object is ending
    EXPECT_EQ(object.pendingWrite(), queued_size_of(1));
    EXPECT_FALSE(object.is_writing()) << "the beginning of an expression asked writability of an object that was ending";
    ASSERT_NO_FATAL_FAILURE(ended_then_restarted_sends(3, "z"));

    // The end BY UNWINDING of an expression that kept a take a seal not its own completed -- `publish_to()`
    // completes "head", the object begins to end, the next operand throws -- cuts nothing of "head" and asks nothing
    // of an object that is ending (a mutant: the end by unwinding asks of it all the same).
    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms)) << "the object watches writability with nothing queued";
    const auto throws = []() -> std::string_view {
        throw std::runtime_error("an operand threw once its object was ending");
    };
    EXPECT_THROW(object << std::string_view("head")
                        << (static_cast<void>(object.publish_to(loopback_of(peer), "p", 1)), object.disconnect(), throws()),
                 std::runtime_error);
    EXPECT_EQ(object.pendingWrite(), queued_size_of(4) + queued_size_of(1)) << "the end by unwinding cut what a seal had completed";
    EXPECT_FALSE(object.is_writing()) << "the end by unwinding of an expression asked writability of an object that was ending";
    ASSERT_TRUE(pump_until([&] { return object.disconnected_events >= 4; }, 1000ms)) << "the object never ended";
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram left as the object ended";
    ASSERT_NO_FATAL_FAILURE(open_again(object));
    object.start();
    object << std::string_view("hello");
    static_cast<void>(pump_until([&] { return object.pendingWrite() == 0u; }, 2000ms));
    EXPECT_EQ(datagram_within(peer, 1000ms), "head") << "what a seal completed before the end by unwinding, at the restart";
    EXPECT_EQ(datagram_within(peer, 1000ms), "p");
    EXPECT_EQ(datagram_within(peer, 1000ms), "hello");
    pump_for(300ms);
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram followed it";
    EXPECT_EQ(object.disconnected_events, 4u);
}

/// What the seal at the BEGINNING of an expression completes leaves -- a datagram under construction there
/// is complete, and nothing else asks the loop for it: the expression does, whatever becomes of its own. A raw `out()`
/// build, then an expression the transport refuses whole: the raw build leaves -- an end that asks only for a queue
/// larger than at its construction leaves it waiting for ever (red there; 3.3 asked for writability
/// at every publish; a mutant holds it). `object` is started, its destination `peer`.
template <typename Object>
void
a_raw_build_an_expression_completes_leaves(Object &object, qb::io::transport::udp &peer) {
    const std::string too_long(qb::io::udp::socket::MaxDatagramSize + 1u, 'x');
    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms)) << "the object watches writability with nothing queued";
    object.out() << std::string_view("raw");
    object << too_long;
    EXPECT_EQ(object.pendingWrite(), queued_size_of(3)) << "the expression refused whole took the raw build with it";
    drains_to(object, peer, {"raw"}, "a raw build, then an expression refused whole");
    EXPECT_EQ(object.dropped_writes(), 0u);
    EXPECT_EQ(object.disconnected_events, 0u);
}

/// The same for the head of an expression SPLIT by an operand that publishes (the limit the builder's doc names), the
/// inner publish refused, and the outer's own next operand refused too: the head -- complete since the inner
/// expression's construction sealed it, never cut by the outer refusal -- leaves alone. An end that asks only for what
/// its builder took leaves it with no asker, for ever on an object that only writes (a mutant holds it); an end that
/// asks for the queue's size lets it leave (a pin there). `object` is started, its destination `peer`.
template <typename Object>
void
the_head_a_split_expression_completed_leaves(Object &object, qb::io::transport::udp &peer) {
    const std::string too_long(qb::io::udp::socket::MaxDatagramSize + 1u, 'x');
    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms)) << "the object watches writability with nothing queued";
    const auto publishes_too_long = [&]() -> std::string const & {
        object << too_long; // refused whole: it takes nothing
        return too_long;
    };
    object << std::string_view("head") << publishes_too_long();
    EXPECT_EQ(object.pendingWrite(), queued_size_of(4)) << "the head the split completed was cut with the outer expression";
    drains_to(object, peer, {"head"}, "the head of an expression split by a publish, both refused after it");
    EXPECT_EQ(object.dropped_writes(), 0u);
    EXPECT_EQ(object.disconnected_events, 0u);
}

/// A datagram built in a DESTRUCTOR that runs during an exception's unwinding leaves whole --
/// `~goodbye() { object << "bye"; }` of a guard the throw destroys, and the same through a builder held by name in such
/// a destructor. The builder reads `std::uncaught_exceptions()` at its construction AND at its end: one read at the end
/// alone (`> 0`) takes that end for an unwinding and cuts the goodbye (two mutants, `_unwinding(0)` and the
/// one-read form). A pin: what the construction's read buys. `object` is started, its destination
/// `peer`; `publish` is the async base's (`Base`).
template <typename Object, typename Base>
void
a_datagram_built_in_a_destructor_during_an_unwinding_leaves_whole(Object &object, qb::io::transport::udp &peer) {
    struct goodbye {
        Object &o;
        ~goodbye() {
            o << std::string_view("bye");
        }
    };
    struct goodbye_by_name {
        Object &o;
        ~goodbye_by_name() {
            auto &&datagram = static_cast<Base &>(o).publish();
            datagram << std::string_view("so");
            datagram << std::string_view("-long");
        }
    };
    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms)) << "the object watches writability with nothing queued";
    bool unwound = false;
    try {
        goodbye guard{object};
        throw std::runtime_error("the scope of the guard unwound");
    } catch (std::runtime_error const &) {
        unwound = true;
    }
    ASSERT_TRUE(unwound);
    drains_to(object, peer, {"bye"}, "a datagram built in a destructor during an unwinding");
    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms));
    unwound = false;
    try {
        goodbye_by_name guard{object};
        throw std::runtime_error("the scope of the guard unwound");
    } catch (std::runtime_error const &) {
        unwound = true;
    }
    ASSERT_TRUE(unwound);
    drains_to(object, peer, {"so-long"}, "a builder held by name in a destructor during an unwinding");
    EXPECT_EQ(object.disconnected_events, 0u);
}

/// What `writer`'s expression awaits in the case below: it tells that the operands before it were appended -- the
/// expression's head is taken --, waits for another coroutine's `publish_to()`, a millisecond at a time, a second at
/// most, and returns an operand past `MaxDatagramSize`.
inline qb::io::async::task<std::string>
too_long_once_another_published(bool *head_taken, bool const *published) {
    *head_taken = true;
    for (int i = 0; i < 1000 && !*published; ++i)
        co_await qb::io::async::sleep(1ms);
    co_return std::string(qb::io::udp::socket::MaxDatagramSize + 1u, 'x');
}

/// The shape of the case above, and during the suspension ANOTHER coroutine queues a datagram with
/// `publish_to()` -- a seal: the head the expression took is complete, no longer under construction. Resumed, the
/// expression's next operand, past `MaxDatagramSize`, is refused and cut alone: the head is not in what is cut. An
/// end that asks only for what its builder took and no refusal undid leaves "head:" and the other coroutine's "p"
/// queued for ever on an object that only writes (red there). The builder keeps what a seal not its own completed
/// (`_kept`: two mutants), and both leave, in order. In a build without NDEBUG the builder's check
/// stops the program at the resumed operand (a death test there). `writer` is started, its destination `peer`.
inline void
an_expression_split_at_a_co_await_keeps_what_another_seal_completed(OutputOnly &writer, qb::io::transport::udp &peer) {
    ASSERT_TRUE(pump_until([&] { return !writer.is_writing(); }, 2000ms)) << "the writer watches writability with nothing queued";
    bool       head_taken = false, published = false, done = false;
    const auto to = loopback_of(peer);
    qb::io::async::coro_scheduler().spawn([&writer, &head_taken, &published, &done]() -> qb::io::async::task<void> {
        writer << std::string_view("head:") << co_await too_long_once_another_published(&head_taken, &published);
        done = true;
    });
    qb::io::async::coro_scheduler().spawn([&writer, &head_taken, &published, to]() -> qb::io::async::task<void> {
        for (int i = 0; i < 1000 && !head_taken; ++i)
            co_await qb::io::async::sleep(1ms);
        published = writer.publish_to(to, "p", 1) != nullptr;
    });
    ASSERT_TRUE(pump_until([&] { return done; }, 5000ms)) << "the coroutine never ended";
    ASSERT_TRUE(published) << "the other coroutine's publish_to() queued nothing during the suspension: the case proves nothing";
    drains_to(writer, peer, {"head:", "p"}, "an expression split at a co_await, another coroutine's publish_to() in the suspension");
    EXPECT_EQ(writer.dropped_writes(), 0u);
    EXPECT_EQ(writer.disconnected_events, 0u);
}

/// An operand that RUNS the loop -- a nested `run()` -- is forbidden in an
/// expression as a `co_await` is. On an idle write-only object that pass touches nothing of the object: "a" and "b"
/// stay ONE datagram, and it leaves -- the release behaviour, pinned. In a build without NDEBUG the builder's check
/// stops the program at the operand after the nested run (a death test there). `writer` is started, its destination
/// `peer`.
inline void
an_operand_that_runs_the_loop_in_an_expression(OutputOnly &writer, qb::io::transport::udp &peer) {
    ASSERT_TRUE(pump_until([&] { return !writer.is_writing(); }, 2000ms)) << "the writer watches writability with nothing queued";
    writer << std::string_view("a") << (static_cast<void>(qb::io::async::run(EVRUN_NOWAIT)), std::string_view("b"));
    EXPECT_EQ(writer.pendingWrite(), queued_size_of(2)) << "an operand that ran the loop of an idle object split its expression";
    drains_to(writer, peer, {"ab"}, "an operand that ran the loop of an idle object");
    EXPECT_EQ(writer.disconnected_events, 0u);
}

/// What `writer`'s expression awaits in the case below: a later pass of the loop, then a throw.
inline qb::io::async::task<std::string_view>
throws_after_a_pass(bool const throws) {
    co_await qb::io::async::sleep(1ms);
    if (throws)
        throw std::runtime_error("the awaited operand threw after a pass of the loop");
    co_return std::string_view("never");
}

/// An expression held across a pass of its loop that ends BY UNWINDING -- its awaited operand
/// throws after the pass -- is cut and asks nothing, as any expression an exception unwinds, and the builder's check (a
/// build without NDEBUG) stops nothing there: it looks at the operands and at a normal end, never at an end by
/// unwinding (a mutant, a check at that end too: the program stops). The throw reaches the coroutine, nothing of
/// "head:" leaves, and the object goes on. `writer` is started, its destination `peer`.
inline void
an_expression_unwound_after_a_pass_is_cut(OutputOnly &writer, qb::io::transport::udp &peer) {
    ASSERT_TRUE(pump_until([&] { return !writer.is_writing(); }, 2000ms)) << "the writer watches writability with nothing queued";
    const std::size_t writes = writer.writes, eos = writer.eos_events;
    bool              caught = false, done = false;
    qb::io::async::coro_scheduler().spawn([&writer, &caught, &done]() -> qb::io::async::task<void> {
        try {
            writer << std::string_view("head:") << co_await throws_after_a_pass(true);
        } catch (std::runtime_error const &) {
            caught = true;
        }
        done = true;
    });
    ASSERT_TRUE(pump_until([&] { return done; }, 5000ms)) << "the coroutine never ended";
    EXPECT_TRUE(caught) << "the awaited operand's throw did not reach the coroutine";
    EXPECT_EQ(writer.pendingWrite(), 0u) << "what an expression an exception unwound took stayed queued";
    pump_for(100ms);
    EXPECT_EQ(writer.writes, writes) << "a write pass ran for an expression that left nothing";
    EXPECT_EQ(writer.eos_events, eos) << "an eos was handed for an expression that left nothing";
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "something of the expression an exception unwound left";
    writer << std::string_view("after");
    drains_to(writer, peer, {"after"}, "the statement after an expression unwound after a pass");
    EXPECT_EQ(writer.disconnected_events, 0u);
}

/// The builder's check keeps the pass each builder began in OUTSIDE the builder -- a table of
/// the thread's, sixteen entries, which each end clears of its own -- so that NDEBUG changes no layout. Forty
/// expressions from ONE call site, each in a pass of its own (the loop runs once between two of them): each is checked
/// against the pass it began in, none stops the program, and forty datagrams leave, in order. The construction drops
/// what the table holds of its own address, so the forty hold even under a mutant whose end keeps its entry (with
/// neither that drop nor the mark, the table fills after sixteen and the seventeenth expression, at the sixteenth's
/// address, is read against the sixteenth's pass): that mutant's witness is the death test of sixteen builders ended
/// at sixteen addresses, below. A pin in every build. `writer` is started,
/// its destination `peer`.
inline void
expressions_in_passes_of_their_own_are_held_to_their_own(OutputOnly &writer, qb::io::transport::udp &peer) {
    ASSERT_TRUE(pump_until([&] { return !writer.is_writing(); }, 2000ms)) << "the writer watches writability with nothing queued";
    std::vector<std::string> sent;
    for (int i = 0; i < 40; ++i) {
        const unsigned int pass = qb::io::async::listener::current.loop().iteration();
        writer << std::to_string(i);
        sent.push_back(std::to_string(i));
        qb::io::async::run(EVRUN_NOWAIT);
        ASSERT_NE(qb::io::async::listener::current.loop().iteration(), pass)
            << "no pass of the loop between two expressions: the case proves nothing";
    }
    drains_to(writer, peer, sent, "forty expressions, each in a pass of its own");
    EXPECT_EQ(writer.dropped_writes(), 0u);
    EXPECT_EQ(writer.disconnected_events, 0u);
}

/// Builders that END OUT OF ORDER -- `new auto(publish())`, which only a test does: a builder is
/// for an expression or a scope, whose ends come in order -- leave the table of passes right: the first one's entry
/// goes from under the second's, which moves down and stays its own. `first` takes "a"; `second`'s construction seals
/// it and takes "b"; `first` ends -- its seal completes "b" --; `second` takes "c" in the same pass, which its check
/// finds and passes, and ends. Three datagrams leave: "a", "b", "c". A pin in every build (a coverage run found
/// the table's out-of-order removal never run). `writer` is started, its destination `peer`.
inline void
builders_that_end_out_of_order_are_each_held_to_their_own(OutputOnly &writer, qb::io::transport::udp &peer) {
    using base = qb::io::async::output<OutputOnly>;
    ASSERT_TRUE(pump_until([&] { return !writer.is_writing(); }, 2000ms)) << "the writer watches writability with nothing queued";
    auto *first = new auto(static_cast<base &>(writer).publish());
    *first << std::string_view("a");
    auto *second = new auto(static_cast<base &>(writer).publish());
    *second << std::string_view("b");
    delete first;
    *second << std::string_view("c");
    delete second;
    drains_to(writer, peer, {"a", "b", "c"}, "builders that end out of order");
    EXPECT_EQ(writer.dropped_writes(), 0u);
    EXPECT_EQ(writer.disconnected_events, 0u);
}

/// The case above with a pass of the loop after `first` ended -- `second` is held across it,
/// what the texts forbid: in a build without NDEBUG its check, at "c", still finds the pass `second` began in -- the
/// table moved its entry down -- and stops the program (a death test there; a mutant: an out-of-order end that moves
/// nothing loses `second`'s entry, and nothing stops). In a release build the pass sends "a" and "b", and "c" is a
/// datagram of its own. `writer` is started, its destination `peer`.
inline void
a_builder_an_earlier_one_ended_under_is_held_to_its_expression(OutputOnly &writer, qb::io::transport::udp &peer) {
    using base = qb::io::async::output<OutputOnly>;
    ASSERT_TRUE(pump_until([&] { return !writer.is_writing(); }, 2000ms)) << "the writer watches writability with nothing queued";
    auto *first = new auto(static_cast<base &>(writer).publish());
    *first << std::string_view("a");
    auto *second = new auto(static_cast<base &>(writer).publish());
    *second << std::string_view("b");
    delete first;
    qb::io::async::run(EVRUN_NOWAIT); // a pass of the loop with `second` alive
    *second << std::string_view("c");
    delete second;
    drains_to(writer, peer, {"a", "b", "c"}, "a builder held across a pass after an earlier one ended out of order");
    EXPECT_EQ(writer.disconnected_events, 0u);
}

/// Each END forgets its pass. The construction drops what the table holds of its OWN address
/// alone, so what builders that ended at OTHER addresses kept is their ends' to remove -- or the table, sixteen
/// entries, fills with them, and a builder that finds it full is not checked. Sixteen builders, each at an address of
/// its own (a test's doing: `new (storage) auto(publish())`), each ended in the pass it began in; then one more, at a
/// seventeenth address, held across a pass of the loop -- what the texts forbid: in a build without NDEBUG its check,
/// at "b", finds the pass it began in and stops the program (a death test there; a mutant: ends that forget nothing
/// leave sixteen addresses no construction drops, the seventeenth builder is not kept, and nothing stops). In a release
/// build that pass writes the first of the sixteen -- a `write()` seals: "a" is complete --, and "b" is a datagram of
/// its own: eighteen leave, in order. `writer` is started, its destination `peer`.
inline void
a_builder_held_across_a_pass_after_sixteen_ended_is_held_to_its_expression(OutputOnly &writer, qb::io::transport::udp &peer) {
    using base      = qb::io::async::output<OutputOnly>;
    using builder_t = decltype(static_cast<base &>(writer).publish());
    ASSERT_TRUE(pump_until([&] { return !writer.is_writing(); }, 2000ms)) << "the writer watches writability with nothing queued";
    struct slot {
        alignas(builder_t) unsigned char octets[sizeof(builder_t)];
    };
    slot                     storage[17];
    std::vector<std::string> sent;
    for (int i = 0; i < 16; ++i) {
        auto *ended = ::new (static_cast<void *>(storage[i].octets)) auto(static_cast<base &>(writer).publish());
        *ended << std::to_string(i);
        std::destroy_at(ended); // in the pass it began in: its end forgets it
        sent.push_back(std::to_string(i));
    }
    auto *held = ::new (static_cast<void *>(storage[16].octets)) auto(static_cast<base &>(writer).publish());
    *held << std::string_view("a");
    qb::io::async::run(EVRUN_NOWAIT); // a pass of the loop with `held` alive
    *held << std::string_view("b");
    std::destroy_at(held);
    sent.emplace_back("a");
    sent.emplace_back("b");
    drains_to(writer, peer, sent, "a builder held across a pass after sixteen others ended");
    EXPECT_EQ(writer.disconnected_events, 0u);
}

/// How a seal not the expression's own completes its head in the case below.
enum class foreign_seal {
    publish_to,      ///< `object << "head" << (object.publish_to(peer, "p", 1), <too long>)`
    destination,     ///< `object << "head" << (object.setDestination(other), <too long>)`
    then_a_throw,    ///< `object << "head" << (object.publish_to(peer, "p", 1), <a throw>)`
    then_a_raw_build ///< `object << "head" << (object.publish_to(peer, "p", 1), object.out() << "x", <too long>)`
};

/// A seal not the expression's own -- `publish_to()`, another destination -- in the evaluation of
/// an operand completes the head the expression took; what the expression does after it -- an operand past
/// `MaxDatagramSize`, refused and cut; a throw, which cuts; an operand appended to a raw `out()` build begun after the
/// seal, refused and cut with it -- never takes that head with it: it is queued, complete, and it LEAVES, with what the
/// seal queued. An end that asks only for what its builder took and no refusal undid leaves "head" and "p" queued
/// for ever on an object that only writes (red there; on a server until its next read). The builder keeps it: the
/// place of the datagram under construction, no longer the one the head went to, tells it (`mind_its_take()`: mutants
/// of the take never minded, of the end that forgets it, and of an end by unwinding that forgets it or
/// never minds it). `object` is started, its destination `peer`; `other` reads what is sent to the other destination.
template <typename Object>
void
what_a_seal_not_its_own_completed_leaves(Object &object, qb::io::transport::udp &peer, qb::io::transport::udp &other, foreign_seal how) {
    const std::string too_long(qb::io::udp::socket::MaxDatagramSize + 1u, 'x');
    const auto        throws = []() -> std::string_view {
        throw std::runtime_error("an operand threw after a seal not its expression's");
    };
    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms)) << "the object watches writability with nothing queued";
    const auto to = loopback_of(peer);
    switch (how) {
        case foreign_seal::publish_to:
            object << std::string_view("head") << (static_cast<void>(object.publish_to(to, "p", 1)), std::string_view(too_long));
            break;
        case foreign_seal::destination:
            object << std::string_view("head") << (object.setDestination(loopback_of(other)), std::string_view(too_long));
            object.setDestination(to);
            break;
        case foreign_seal::then_a_throw:
            EXPECT_THROW(object << std::string_view("head") << (static_cast<void>(object.publish_to(to, "p", 1)), throws()),
                         std::runtime_error);
            break;
        case foreign_seal::then_a_raw_build:
            object << std::string_view("head")
                   << (static_cast<void>(object.publish_to(to, "p", 1)), static_cast<void>(object.out() << std::string_view("x")),
                       std::string_view(too_long));
            break;
    }
    const bool p = how != foreign_seal::destination;
    EXPECT_EQ(object.pendingWrite(), queued_size_of(4) + (p ? queued_size_of(1) : 0u)) << "the head a seal not its own completed was cut";
    drains_to(object, peer, p ? std::vector<std::string>{"head", "p"} : std::vector<std::string>{"head"},
              "what a seal not its expression's completed");
    if (!p) {
        EXPECT_EQ(datagram_within(other, 200ms), "<nothing>") << "something of the cut operand left for the other destination";
    }
    EXPECT_EQ(object.dropped_writes(), 0u);
    EXPECT_EQ(object.disconnected_events, 0u);
}

/// An end never asks the loop for an EMPTY queue. A builder held by name whose datagram is gone by
/// something that is not a refusal of its own: (a) a raw `out()` append the transport refuses in its scope -- it went
/// INTO the builder's datagram, and its guard cut it whole, "a" with it; (b) a `write()` in its scope -- the
/// application's own, which sends "b". An end that asked for what the builder took all the same made a write pass over
/// nothing, and an `event::eos` for output the application's `write()` had sent (b) -- red there. A mutant holds it:
/// an end that asks for an empty queue. In (a) the queue is NOT empty since a raw build that is cut leaves its mark:
/// the end asks for it, and the pass that comes retires it and counts the build -- one drop, nothing sent, and the
/// drain's `event::eos`, as after a datagram the system refuses. `object` is started, its destination `peer`;
/// `publish` is the async base's (`Base`).
template <typename Object, typename Base>
void
an_end_never_asks_for_an_empty_queue(Object &object, qb::io::transport::udp &peer) {
    const std::string too_long(qb::io::udp::socket::MaxDatagramSize + 1u, 'x');
    ASSERT_TRUE(pump_until([&] { return !object.is_writing(); }, 2000ms)) << "the object watches writability with nothing queued";
    const std::size_t eos = object.eos_events;
    {
        auto &&datagram = static_cast<Base &>(object).publish();
        datagram << std::string_view("a");
        object.out() << too_long; // refused: its guard cuts the datagram it went into, "a" with it, and leaves its mark
    }
    EXPECT_EQ(object.pendingWrite(), queued_size_of(0)) << "the raw append refused left more than its mark of the builder's datagram";
    EXPECT_EQ(object.dropped_writes(), 0u) << "the build that was cut is counted when its mark is retired";
    EXPECT_TRUE(pump_until([&] { return object.pendingWrite() == 0u; }, 2000ms))
        << "nothing retired the mark of a raw build cut in a builder's scope";
    EXPECT_EQ(object.dropped_writes(), 1u);
    pump_for(100ms);
    EXPECT_FALSE(object.is_writing()) << "writability is still watched once the mark is retired";
    EXPECT_EQ(object.eos_events, eos + 1u) << "the pass that retired the mark drained the queue: one eos";
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "something of a datagram a raw append cut left";
    const std::size_t eos_of_the_mark = object.eos_events;
    {
        auto &&datagram = static_cast<Base &>(object).publish();
        datagram << std::string_view("b");
        EXPECT_GT(object.write(), 0) << "the application's own write() sent nothing";
    }
    EXPECT_EQ(object.pendingWrite(), 0u);
    EXPECT_FALSE(object.is_writing()) << "the end of a builder whose datagram a write() sent asked writability of an empty queue";
    pump_for(100ms);
    EXPECT_EQ(object.eos_events, eos_of_the_mark) << "an eos was handed for output the application's own write() had sent";
    EXPECT_EQ(datagram_within(peer, 1000ms), "b") << "what the application's write() sent";
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram followed it";
    // (c): the same at an end BY UNWINDING -- the scope of (b), and then a throw. The builder keeps what the
    // write's seal completed of it, and nothing of it is left to ask for (a mutant: an end by unwinding that asks
    // for an empty queue).
    try {
        auto &&datagram = static_cast<Base &>(object).publish();
        datagram << std::string_view("c");
        EXPECT_GT(object.write(), 0) << "the application's own write() sent nothing";
        throw std::runtime_error("the scope of a named builder unwound after a write() sent its datagram");
    } catch (std::runtime_error const &) {
    }
    EXPECT_EQ(object.pendingWrite(), 0u);
    EXPECT_FALSE(object.is_writing()) << "the end by unwinding of a builder whose datagram a write() sent asked writability of an empty queue";
    pump_for(100ms);
    EXPECT_EQ(object.eos_events, eos_of_the_mark) << "an eos was handed for output a write() had sent before its builder unwound";
    EXPECT_EQ(datagram_within(peer, 1000ms), "c") << "what the application's write() sent";
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram followed it";
    EXPECT_EQ(object.disconnected_events, 0u);
}

/// `publish_to()` -- and `publish(data, size)`, which calls it -- on an
/// async object asks NOTHING of its loop, as in 3.3: its datagram leaves with the next write pass -- one an
/// expression that queues asks for, `ready_to_write()`, the write half after a read. Outside a read, on an idle object,
/// it WAITS: alone; behind an expression the transport refuses whole, which asks for nothing (the rule an AF_UNIX
/// destination's pacing rests on: a head kept for a would-block is never tried for a publish that queued nothing --
/// two mutants hold it); behind an expression that took an operand and was refused, or unwound, and a
/// `publish()` whose operand is refused: what each took is cut, and asks for nothing (three mutants: a take whose place
/// is not kept, twice; an end by unwinding that asks for any queue). `ready_to_write()` sends it. A pin of the
/// texts: `publish_to()` asks for no pass -- an overload of it on the async bases makes `object.publish_to(...)`
/// ambiguous wherever the object derives from a base and the transport itself, as this file's write-only object does.
/// And behind an operand whose PUT throws: qb's own json, a string that is no UTF-8, after
/// its expression took something -- `object << "a" << j`, `publish("ab", j)`, `publish() << j`. The transport's guard
/// cut the datagram, what was taken with it: nothing of the expression is queued, and nothing is asked. An end by
/// unwinding that reads that cut as a seal not its own keeps a take it no longer has, and asks -- "p" leaves (red
/// there; a mutant: a put that threw keeps the take's flag). The same throw CAUGHT in the scope of a builder held by
/// name: its normal end asks nothing for the cut either, and what follows the throw there is refused, as after any
/// refusal, even behind a `publish_to()` -- a suffix never leaves alone (a mutant: a put that threw refuses nothing
/// after it). `object` is started, its destination `peer`; `publish` is the async base's (`Base`).
template <typename Object, typename Base>
void
publish_to_asks_nothing_of_the_loop(Object &object, qb::io::transport::udp &peer) {
    const std::string too_long(qb::io::udp::socket::MaxDatagramSize + 1u, 'x');
    const auto        throws = []() -> std::string_view {
        throw std::runtime_error("an operand threw after its expression took one");
    };
    const auto idle = [&] {
        return pump_until([&] { return !object.is_writing(); }, 2000ms);
    };
    const auto waits_until_asked = [&](char const *what) {
        pump_for(150ms);
        EXPECT_EQ(object.pendingWrite(), queued_size_of(1)) << what << ": publish_to()'s datagram did not wait";
        EXPECT_FALSE(object.is_writing()) << what << ": writability was asked for";
        EXPECT_EQ(datagram_within(peer, 50ms), "<nothing>") << what << ": publish_to()'s datagram left with nothing asked";
        object.ready_to_write();
        drains_to(object, peer, {"p"}, what);
    };
    const auto to = loopback_of(peer);
    ASSERT_TRUE(idle()) << "the object watches writability with nothing queued";
    ASSERT_NE(object.publish_to(to, "p", 1), nullptr);
    waits_until_asked("publish_to() alone");
    ASSERT_TRUE(idle());
    ASSERT_NE(object.publish_to(to, "p", 1), nullptr);
    object << too_long;
    waits_until_asked("publish_to(), then an expression the transport refuses whole");
    ASSERT_TRUE(idle());
    ASSERT_NE(object.publish_to(to, "p", 1), nullptr);
    object << std::string_view("a") << too_long;
    waits_until_asked("publish_to(), then an expression that took an operand and was refused");
    ASSERT_TRUE(idle());
    ASSERT_NE(object.publish_to(to, "p", 1), nullptr);
    EXPECT_THROW(object << std::string_view("a") << throws(), std::runtime_error);
    waits_until_asked("publish_to(), then an expression that took an operand and unwound");
    ASSERT_TRUE(idle());
    ASSERT_NE(object.publish_to(to, "p", 1), nullptr);
    static_cast<Base &>(object).publish() << too_long;
    waits_until_asked("publish_to(), then publish() with its operand refused");

    qb::json no_utf8;
    no_utf8["k"] = std::string("\xff");
    ASSERT_TRUE(idle());
    ASSERT_NE(object.publish_to(to, "p", 1), nullptr);
    EXPECT_THROW(object << std::string_view("a") << no_utf8, qb::json::exception) << "the json put did not throw: the leg proves nothing";
    waits_until_asked("publish_to(), then an expression whose second operand's put threw");
    ASSERT_TRUE(idle());
    ASSERT_NE(object.publish_to(to, "p", 1), nullptr);
    EXPECT_THROW(static_cast<Base &>(object).publish(std::string_view("ab"), no_utf8), qb::json::exception);
    waits_until_asked("publish_to(), then publish(a, b) whose second operand's put threw");
    ASSERT_TRUE(idle());
    ASSERT_NE(object.publish_to(to, "p", 1), nullptr);
    EXPECT_THROW(static_cast<Base &>(object).publish() << no_utf8, qb::json::exception);
    waits_until_asked("publish_to(), then publish() whose operand's put threw");
    ASSERT_TRUE(idle());
    ASSERT_NE(object.publish_to(to, "p", 1), nullptr);
    {
        auto &&datagram = static_cast<Base &>(object).publish();
        datagram << std::string_view("a");
        EXPECT_THROW(datagram << no_utf8, qb::json::exception);
    }
    waits_until_asked("publish_to(), then a named builder whose operand's put threw, caught in its scope");
    ASSERT_TRUE(idle());
    {
        auto &&datagram = static_cast<Base &>(object).publish();
        datagram << std::string_view("a");
        EXPECT_THROW(datagram << no_utf8, qb::json::exception);
        ASSERT_NE(object.publish_to(to, "p", 1), nullptr);
        datagram << std::string_view("c"); // refused: its builder's datagram was cut
    }
    waits_until_asked("a named builder whose operand's put threw, then publish_to(), then another operand");
    EXPECT_EQ(object.dropped_writes(), 0u);
    EXPECT_EQ(object.disconnected_events, 0u);
}

/// Every datagram a handler queues LEAVES, however it queued them, in the dispatch that handed the request over. The
/// write half that follows the dispatch of a message makes ONE write pass: it wrote one datagram, so a handler that
/// queued more than one through what asks nothing of the loop -- `publish(data, size)`, `publish_to()`, a raw `out()`
/// build -- had the first written and the others left with no asker, until the server's next read: for ever on a quiet
/// server (red before QB-1284, at the second datagram). That pass then watched writability for what it left, a
/// datagram a pass: with a request waiting at every pass the queue grew by a datagram a request. A pass now writes
/// ON, whatever the destination's family (`detail::write_on()`, as it did for an AF_UNIX one): every datagram the
/// handler queued is written by that dispatch, which leaves readability alone watched (held by a mutant: a pass that
/// writes one datagram). Over the IPv4 loopback. `server` is started; `peer` sends `request` and reads `to_peer`, in
/// order; `other` reads `to_other` ("notify"'s second datagram).
inline void
every_datagram_a_handler_queued_leaves(Server &server, qb::io::transport::udp &peer, qb::io::transport::udp &other, std::string_view request,
                                       std::vector<std::string> const &to_peer, std::vector<std::string> const &to_other) {
    const auto server_at = qb::io::endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());
    server.notice_to     = loopback_of(other);
    ASSERT_TRUE(pump_until([&] { return !server.is_writing(); }, 2000ms)) << "the server watches writability with nothing queued";
    const std::size_t handed = server.received.size(), writes = server.writes, eos = server.eos_events;
    ASSERT_EQ(peer.transport().write(request.data(), request.size(), server_at), static_cast<int>(request.size()));
    // One pass at a time, up to the dispatch that hands the request over: its write half has written EVERY datagram
    // the handler queued, and nothing is left to watch a writability for.
    for (int pass = 0; pass < 5000 && server.received.size() == handed; ++pass) {
        qb::io::async::run(EVRUN_NOWAIT);
        if (server.received.size() == handed)
            std::this_thread::sleep_for(1ms);
    }
    ASSERT_GT(server.received.size(), handed) << "the server never handled \"" << request << "\"";
    ASSERT_GT(to_peer.size() + to_other.size(), 1u) << "the handler queues a single datagram: the case proves nothing";
    EXPECT_EQ(server.writes - writes, to_peer.size() + to_other.size())
        << "the write half of the dispatch did not write every datagram its handler queued";
    EXPECT_EQ(server.pendingWrite(), 0u) << "what the handler queued behind its first datagram stayed queued for a later pass";
    EXPECT_FALSE(server.is_writing()) << "the dispatch left writability watched with nothing queued";
    for (auto const &datagram : to_peer)
        EXPECT_EQ(datagram_within(peer, 1000ms), datagram) << "a datagram the handler queued for its sender never left";
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram followed";
    for (auto const &datagram : to_other)
        EXPECT_EQ(datagram_within(other, 1000ms), datagram) << "the datagram the handler queued for another peer never left";
    EXPECT_EQ(datagram_within(other, 200ms), "<nothing>") << "a datagram followed, to the other peer";
    EXPECT_EQ(server.writes - writes, to_peer.size() + to_other.size()) << "one write a datagram queued";
    EXPECT_FALSE(server.is_writing()) << "the drain did not go back to readability alone";
    EXPECT_EQ(server.eos_events - eos, 1u) << "the drain of what one handler queued is one eos";
    EXPECT_EQ(server.dropped_writes(), 0u);
    EXPECT_EQ(server.disconnected_events, 0u);
}

/// The object that is ENDING: its handler queued three datagrams, and the end of the read ended it
/// (`LeavesAtTheReadsEnd`) -- before the dispatch's write half. That half is the object's LAST pass -- the event its
/// `disconnect()` fed ends it when the loop next dispatches it, in the same iteration --, and it writes everything
/// the handler queued: nothing is watched nor asked for an object that is ending, so what that pass left never left.
/// It wrote the first datagram alone, the two others kept for a restart: an answer made of three statements, ONE
/// datagram in 3.3.0 and delivered whole there, lost its second and its third (red before: one write; held by a
/// mutant: the last pass keeps its budget of one). The end's event comes, the object ends with nothing queued, and,
/// started again on a socket opened anew, it sends nothing of that answer a second time. `server` is started on the
/// IPv4 loopback; `peer` sends a datagram and reads.
inline void
an_object_ended_before_its_write_half_writes_what_its_handler_queued(LeavesAtTheReadsEnd &server, qb::io::transport::udp &peer) {
    const auto server_at = qb::io::endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());
    ASSERT_TRUE(pump_until([&] { return !server.is_writing(); }, 2000ms)) << "the server watches writability with nothing queued";
    ASSERT_EQ(peer.transport().write("three", 5, server_at), 5);
    ASSERT_TRUE(pump_until([&] { return server.disconnected_events > 0; }, 2000ms)) << "the server never ended";
    ASSERT_EQ(server.received, 1u);
    EXPECT_EQ(server.writes, 3u) << "the write half of the dispatch that ended the object did not write what its handler queued";
    EXPECT_EQ(server.pendingWrite(), 0u) << "a datagram the handler queued before the end stayed queued";
    EXPECT_EQ(datagram_within(peer, 1000ms), "one") << "the first datagram the handler queued";
    EXPECT_EQ(datagram_within(peer, 1000ms), "two") << "the second: queued before the end, it leaves before it";
    EXPECT_EQ(datagram_within(peer, 1000ms), "six") << "the third";
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram followed";
    ASSERT_NO_FATAL_FAILURE(open_again(server));
    server.start();
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "started again, the object sent a datagram of the answer a second time";
    EXPECT_EQ(server.writes, 3u);
    EXPECT_EQ(server.disconnected_events, 1u) << "the object ended again";
    EXPECT_EQ(server.dropped_writes(), 0u);
}

/// `publish_to()`'s rule, for a raw `out()` build: it asks nothing of the loop, and the expression after it asks for
/// it only when ITS beginning seals it (`a_raw_build_an_expression_completes_leaves()`: a raw build an expression finds
/// open leaves, whatever becomes of that expression). Sealed by something else first -- another destination, a
/// `publish_to()` --, the raw build is complete, and an expression the transport then refuses whole, or one that
/// unwinds, asks for nothing: it WAITS on an idle object, until `ready_to_write()`. A pin of the texts:
/// "a raw build is sealed by its next publish expression, which asks the loop to write it" held only
/// where that expression found it open. `object` is started, its destination `peer`; `other` is another destination.
template <typename Object>
void
a_raw_build_something_else_sealed_waits_until_asked(Object &object, qb::io::transport::udp &peer, qb::io::transport::udp &other) {
    const std::string too_long(qb::io::udp::socket::MaxDatagramSize + 1u, 'x');
    const auto        throws = []() -> std::string_view {
        throw std::runtime_error("an operand threw behind a raw build something else had sealed");
    };
    const auto idle = [&] {
        return pump_until([&] { return !object.is_writing(); }, 2000ms);
    };
    const auto waits_until_asked = [&](std::size_t queued, std::vector<std::string> const &sent, char const *what) {
        pump_for(150ms);
        EXPECT_EQ(object.pendingWrite(), queued) << what << ": what was queued did not wait";
        EXPECT_FALSE(object.is_writing()) << what << ": writability was asked for";
        EXPECT_EQ(datagram_within(peer, 50ms), "<nothing>") << what << ": the raw build left with nothing asked";
        object.ready_to_write();
        drains_to(object, peer, sent, what);
    };
    const auto to = loopback_of(peer);
    ASSERT_TRUE(idle()) << "the object watches writability with nothing queued";
    object.out() << std::string_view("raw");
    object.setDestination(loopback_of(other)); // another destination: a seal
    object << too_long;                        // finds nothing open, and is refused whole
    object.setDestination(to);
    waits_until_asked(queued_size_of(3), {"raw"}, "a raw build, another destination, then an expression refused whole");
    EXPECT_EQ(datagram_within(other, 200ms), "<nothing>") << "something left for the other destination";
    ASSERT_TRUE(idle());
    object.out() << std::string_view("raw");
    ASSERT_NE(object.publish_to(to, "p", 1), nullptr); // a seal
    EXPECT_THROW(object << std::string_view("a") << throws(), std::runtime_error);
    waits_until_asked(queued_size_of(3) + queued_size_of(1), {"raw", "p"}, "a raw build, publish_to(), then an expression that unwound");
    EXPECT_EQ(object.dropped_writes(), 0u);
    EXPECT_EQ(object.disconnected_events, 0u);
}

/// The table of passes holds nothing of a builder that never ended as THIS build ends one. In a program
/// whose translation units disagree on NDEBUG the linker keeps ONE destructor, and it may be a Release unit's, which
/// forgets nothing: every expression a Debug unit's constructor kept then leaves its entry, sixteen of them from one
/// call site fill the table with one address, and the seventeenth -- not kept -- was read against the sixteenth's pass:
/// a correct program stopped (witnessed by such a program, built outside this suite: two translation units, the one
/// compiled with NDEBUG first in the link). Here, in ONE build: builders made one after the other at ONE address and
/// never ended -- each new over the one before, a test's doing --, each in a pass of its own. The construction drops
/// what the table holds of its address, and a builder reads the table only when its OWN constructor kept
/// it there: no check ever reads another builder's pass (red with neither the drop nor the mark: stopped at the
/// seventeenth). A pin in every build -- the drop's own witness is the death test below. What each
/// builder took is complete at the next seal, and leaves. `writer` is started, its destination `peer`.
inline void
a_builder_made_where_one_never_ended_is_held_to_its_own_pass(OutputOnly &writer, qb::io::transport::udp &peer) {
    using base      = qb::io::async::output<OutputOnly>;
    using builder_t = decltype(static_cast<base &>(writer).publish());
    ASSERT_TRUE(pump_until([&] { return !writer.is_writing(); }, 2000ms)) << "the writer watches writability with nothing queued";
    alignas(builder_t) unsigned char storage[sizeof(builder_t)];
    std::vector<std::string>         sent;
    for (int i = 0; i < 20; ++i) {
        const unsigned int pass      = qb::io::async::listener::current.loop().iteration();
        auto              *abandoned = ::new (static_cast<void *>(storage)) auto(static_cast<base &>(writer).publish());
        *abandoned << std::to_string(i); // checked against the pass it began in: its own
        sent.push_back(std::to_string(i));
        qb::io::async::run(EVRUN_NOWAIT); // and never ended: its storage is the next builder's
        ASSERT_NE(qb::io::async::listener::current.loop().iteration(), pass)
            << "no pass of the loop between two builders: the case proves nothing";
    }
    auto *last = ::new (static_cast<void *>(storage)) auto(static_cast<base &>(writer).publish());
    *last << std::string_view("end");
    std::destroy_at(last);
    sent.emplace_back("end");
    drains_to(writer, peer, sent, "builders made at one address, none of them ended but the last");
    EXPECT_EQ(writer.dropped_writes(), 0u);
    EXPECT_EQ(writer.disconnected_events, 0u);
}

/// What the construction's drop is FOR, now that a builder reads the table only when its own
/// constructor kept it there. Twenty builders made at ONE address and never ended, each in a pass of its own -- what a
/// program that mixes NDEBUG leaves --: without the drop their entries fill the table, sixteen of one address, and a
/// builder made afterwards at ANOTHER address finds it full, is not kept, and is not checked. That one is held across a
/// pass of the loop -- what the texts forbid --: in a build without NDEBUG its check, at "b", stops the program (a
/// death test there; a mutant, a construction that drops nothing: nothing stops). In a release build nothing is
/// checked, and no write pass runs while it is held -- what the twenty queued has left, and nothing asks for a datagram
/// under construction --: "b" joins "a", and twenty-one leave, in order. (A pass wrote ONE datagram: the twenty left a
/// backlog, the pass under `held` wrote its head, and that `write()` sealed "a" -- two datagrams, by what a pass left.)
/// `writer` is started, its destination `peer`.
inline void
a_builder_held_across_a_pass_where_others_never_ended_is_held_to_its_expression(OutputOnly &writer, qb::io::transport::udp &peer) {
    using base      = qb::io::async::output<OutputOnly>;
    using builder_t = decltype(static_cast<base &>(writer).publish());
    ASSERT_TRUE(pump_until([&] { return !writer.is_writing(); }, 2000ms)) << "the writer watches writability with nothing queued";
    struct slot {
        alignas(builder_t) unsigned char octets[sizeof(builder_t)];
    };
    slot                     storage[2];
    std::vector<std::string> sent;
    for (int i = 0; i < 20; ++i) {
        auto *abandoned = ::new (static_cast<void *>(storage[0].octets)) auto(static_cast<base &>(writer).publish());
        *abandoned << std::to_string(i);
        sent.push_back(std::to_string(i));
        qb::io::async::run(EVRUN_NOWAIT); // and never ended: its storage is the next builder's
    }
    // What the twenty queued leaves first, whatever a pass writes: a write pass under `held` would seal "a" where it
    // found it, and what a release build sends would be told by the backlog.
    ASSERT_TRUE(pump_until([&] { return writer.pendingWrite() == 0u; }, 2000ms)) << "what the twenty builders queued never left";
    auto *held = ::new (static_cast<void *>(storage[1].octets)) auto(static_cast<base &>(writer).publish());
    *held << std::string_view("a");
    qb::io::async::run(EVRUN_NOWAIT); // a pass of the loop with `held` alive
    *held << std::string_view("b");
    std::destroy_at(held);
    sent.emplace_back("ab");
    drains_to(writer, peer, sent, "a builder held across a pass where twenty others never ended");
    EXPECT_EQ(writer.disconnected_events, 0u);
}

/// The BOUND of the check, in one build: the table of passes holds sixteen builders, and one
/// made while sixteen are alive is not kept -- so it is not marked, and is never checked: not at its operands, not at
/// its end, whatever the table holds by then. Sixteen builders alive at once, each with what it took; a seventeenth;
/// the sixteen end, no pass having run (each is held to its own, and passes); then the seventeenth is held across a
/// pass of the loop -- what the texts forbid, and what the check stops for a builder it keeps (the death tests) --:
/// nothing stops it, in a build without NDEBUG as in a release build. The documented limit of a debug aid, pinned: an
/// unmarked builder's `operator<<` and its end read nothing of the table. What each builder took is complete at the
/// next seal and leaves, in order; the pass's first `write()` seals -- "a" is complete --, and "b" is a
/// datagram of its own. `writer` is started, its destination `peer`.
inline void
a_builder_made_past_the_sixteenth_alive_is_not_checked(OutputOnly &writer, qb::io::transport::udp &peer) {
    using base      = qb::io::async::output<OutputOnly>;
    using builder_t = decltype(static_cast<base &>(writer).publish());
    ASSERT_TRUE(pump_until([&] { return !writer.is_writing(); }, 2000ms)) << "the writer watches writability with nothing queued";
    struct slot {
        alignas(builder_t) unsigned char octets[sizeof(builder_t)];
    };
    slot                     storage[17];
    builder_t               *alive[16];
    std::vector<std::string> sent;
    for (int i = 0; i < 16; ++i) {
        alive[i] = ::new (static_cast<void *>(storage[i].octets)) auto(static_cast<base &>(writer).publish());
        *alive[i] << std::to_string(i);
        sent.push_back(std::to_string(i));
    }
    // The table is full: this one is not kept.
    auto *past = ::new (static_cast<void *>(storage[16].octets)) auto(static_cast<base &>(writer).publish());
    *past << std::string_view("z");
    sent.emplace_back("z");
    for (auto *builder : alive)
        std::destroy_at(builder); // each ended in the pass it began in; the first end seals "z"
    *past << std::string_view("a");
    const unsigned int pass = qb::io::async::listener::current.loop().iteration();
    qb::io::async::run(EVRUN_NOWAIT); // a pass of the loop with `past` alive
    ASSERT_NE(qb::io::async::listener::current.loop().iteration(), pass) << "no pass of the loop: the case proves nothing";
    *past << std::string_view("b");
    std::destroy_at(past);
    sent.emplace_back("a");
    sent.emplace_back("b");
    drains_to(writer, peer, sent, "seventeen builders alive at once, the seventeenth held across a pass");
    EXPECT_EQ(writer.dropped_writes(), 0u);
    EXPECT_EQ(writer.disconnected_events, 0u);
}

/// What an operand's PUT may do: publish to ANOTHER object. `writer << "a" << operand`, whose
/// put publishes "p" to `other` and writes "x": "ax" is the writer's one datagram, and "p" waits on `other` until it is
/// asked for -- `publish_to()` asks nothing. A pin in every build. `writer` is started, its destination `peer`.
inline void
a_put_that_publishes_to_another_object_leaves_both_datagrams(OutputOnly &writer, qb::io::transport::udp &peer) {
    OutputOnly other;
    ASSERT_TRUE(other.transport().init());
    other.start();
    other.setDestination(loopback_of(peer));
    ASSERT_TRUE(pump_until([&] { return !writer.is_writing() && !other.is_writing(); }, 2000ms))
        << "an object watches writability with nothing queued";
    writer << std::string_view("a") << PublishesFromItsPut{&other, loopback_of(peer)};
    EXPECT_EQ(writer.pendingWrite(), queued_size_of(2)) << "the operand's put did not go into its expression's one datagram";
    EXPECT_EQ(other.pendingWrite(), queued_size_of(1)) << "what the put published to the other object is not queued there";
    drains_to(writer, peer, {"ax"}, "an expression whose operand's put published to another object");
    EXPECT_FALSE(other.is_writing()) << "publish_to() from a put asked writability of the other object";
    other.ready_to_write();
    drains_to(other, peer, {"p"}, "what the put published to the other object");
    EXPECT_EQ(writer.disconnected_events + other.disconnected_events, 0u);
}

/// What it must NOT do: touch the object it is put into. `writer << operand`, whose put publishes to `writer` itself:
/// the transport's append has released the record's padding and not yet written its sizes, the publish seals the
/// datagram under construction and queues behind it, and the append then looked for its record at `begin() +
/// kNoPendingMessage`: the sizes written where no record is, on 3.3 and before the same. A build without NDEBUG stops
/// the program AT the `publish_to()` (the death test's body; a mutant, that assert gone -- an assert after the put
/// stops it once the put has returned). Never run in a release build, where the misuse is undefined behaviour and
/// the texts say so.
inline void
a_put_that_publishes_to_its_own_object(OutputOnly &writer, qb::io::transport::udp &peer) {
    writer << PublishesFromItsPut{&writer, loopback_of(peer)};
}

/// What a transport prints, in a build without NDEBUG, where an operand's put touches the transport it is put into
/// is "... put touched the transport it is put into: <the touch>", each touch its own words; and once the
/// put has returned, for what no member of the transport saw, "... put touched the datagram it is put into: its record
/// is no longer where the append began it" (an assert kept for the queue emptied through the base type). The
/// death tests' patterns are those words, plain.
///
/// Each touch a put must not make of its own object, alone -- `writer << operand`, whose put touches
/// `writer` as `how` says. In a build without NDEBUG the program stops where the touch is made (the death test's
/// bodies): an assert after the put passes a raw `out()` append -- the nested append released the
/// padding a second time and counted its own as payload: nine octets sent for "yx" --, and a touch followed by a
/// throw never reaches it. Never run in a release build. `writer` is started, its destination `peer`.
inline void
a_put_that_touches_its_own_object(OutputOnly &writer, qb::io::transport::udp &peer, put_touch how) {
    qb::io::transport::udp elsewhere;
    ASSERT_NO_FATAL_FAILURE(open_receiver(elsewhere));
    if (how == put_touch::read) {
        // a datagram waits on the writer's own socket: it sends one -- its socket takes a port --, and the peer answers
        writer << std::string_view("hello");
        ASSERT_TRUE(pump_until([&] { return writer.pendingWrite() == 0u; }, 2000ms));
        ASSERT_EQ(datagram_within(peer, 2000ms), "hello");
        ASSERT_EQ(peer.transport().write("r", 1, peer.getSource()), 1);
        ASSERT_GT(qb::io::socket::handle_read_ready(writer.transport().native_handle(), 2000ms), 0) << "no datagram waits on the writer";
    }
    writer << TouchesFromItsPut{&writer, &writer, loopback_of(elsewhere), how};
}

/// The same through TWO puts, one inside the other: `writer << operand`, whose put appends to `other` an
/// operand whose own put publishes to `writer` -- the transport the outer put is still running for. The touch is
/// stopped all the same: what a touch asks is whether its transport is ANYWHERE among the puts that run (a mutant
/// that asks the innermost alone: it is `other`'s, and nothing stops).
inline void
a_put_whose_nested_put_touches_the_first_object(OutputOnly &writer, qb::io::transport::udp &peer) {
    qb::io::transport::udp other;
    ASSERT_TRUE(other.transport().init());
    other.setDestination(loopback_of(peer));
    writer << PutsIntoAnother{&other, PublishesFromItsPut{&writer, loopback_of(peer)}};
}

/// The touch that is a CUT: `auto &&d = writer.publish(); d << operand;`, whose put
/// feeds `d` itself once `d`'s admission can only refuse (the object ended, or its queue set at the cap): no append's
/// entry is reached, the admission's `refuse()` cuts the datagram -- the record the append that runs the put released
/// the padding of, and will write the sizes of. An assert after the put alone stops that once the put has returned,
/// with the words kept for a queue emptied through the base type, and not at all when the put then throws: the record
/// is gone, "z" stays queued where no record describes it. A build without NDEBUG now stops the program AT the cut (a
/// mutant, that assert gone). Never run in a release build. `writer` is started, its destination `peer`.
inline void
a_put_that_feeds_the_builder_it_is_put_into(OutputOnly &writer, bool at_the_cap, bool then_throws) {
    auto &&datagram = static_cast<qb::io::async::output<OutputOnly> &>(writer).publish();
    datagram << FeedsTheBuilderItIsPutInto{&writer, &datagram, at_the_cap, then_throws};
}

/// The other polarity, in every build: a put may touch ANOTHER transport in each of those ways -- a raw append to it, a
/// `write()` of it, another destination for it -- and its own expression's datagram is whole each time; and what
/// touches NOTHING of its own transport is no touch: the destination it has set again, a `publish_to()` the transport
/// refuses (a mutant, a touch that asks whether ANY put runs: the first expression stops a build without NDEBUG).
/// And a CUT made inside a put is another transport's: a raw append to `other` that `other` refuses -- its
/// own guard cuts its datagram while the writer's put still runs -- stops nothing, and both queues are what they were.
/// `other` sends its "y" from inside the second put, before any pass of the loop: it arrives first. `writer` is
/// started, its destination `peer`.
inline void
a_put_may_touch_another_transport_and_nothing_of_its_own(OutputOnly &writer, qb::io::transport::udp &peer) {
    qb::io::transport::udp other, elsewhere;
    ASSERT_TRUE(other.transport().init());
    ASSERT_NO_FATAL_FAILURE(open_receiver(elsewhere));
    other.setDestination(loopback_of(peer));
    ASSERT_TRUE(pump_until([&] { return !writer.is_writing(); }, 2000ms)) << "the writer watches writability with nothing queued";
    writer << std::string_view("a") << TouchesFromItsPut{&other, nullptr, loopback_of(peer), put_touch::raw_append};
    EXPECT_EQ(other.pendingWrite(), queued_size_of(1)) << "the put's raw append to the other transport is not its one datagram";
    writer << std::string_view("b") << TouchesFromItsPut{&other, nullptr, loopback_of(peer), put_touch::write};
    EXPECT_EQ(other.pendingWrite(), 0u) << "the put's write() of the other transport sent nothing";
    writer << std::string_view("c") << TouchesFromItsPut{&other, nullptr, loopback_of(elsewhere), put_touch::another_destination};
    writer << std::string_view("d") << TouchesFromItsPut{&writer, nullptr, loopback_of(peer), put_touch::nothing_of_it};
    writer << std::string_view("e") << TouchesFromItsPut{&other, nullptr, loopback_of(peer), put_touch::refused_append};
    EXPECT_EQ(other.pendingWrite(), queued_size_of(0))
        << "the append the other transport refused inside the put left something of its datagram: more than the mark of its cut build";
    EXPECT_EQ(writer.pendingWrite(), 5u * queued_size_of(2)) << "an expression whose put touched another transport is not one datagram";
    drains_to(writer, peer, {"y", "ax", "bx", "cx", "dx", "ex"}, "expressions whose puts touched another transport, or nothing of their own");
    EXPECT_EQ(writer.dropped_writes(), 0u);
    EXPECT_EQ(writer.disconnected_events, 0u);
}

/// The contract forbids a put every `read()` of its OWN transport -- a put cannot know whether its read
/// will deliver --; the assert stops the read that DELIVERS a datagram, and one that delivers nothing touches
/// nothing. A read that would block, and one whose datagram is taken off the socket and dropped -- longer than
/// what the read may keep --, seal nothing and move neither the source nor the destination: each expression is its one
/// datagram, in every build (a mutant, the assert at `read()`'s entry: the first expression stops a build without
/// NDEBUG). `writer` is started, its destination `peer`.
inline void
a_read_from_a_put_that_delivers_nothing_is_no_touch(OutputOnly &writer, qb::io::transport::udp &peer) {
    // the writer sends one datagram first: its socket takes a port, and a read of it has something to wait for
    writer << std::string_view("hello");
    drains_to(writer, peer, {"hello"}, "the datagram that gives the writer's socket its port");
    const qb::io::endpoint writer_at = peer.getSource();
    int                    answer    = 0;
    writer << std::string_view("a") << TouchesFromItsPut{&writer, nullptr, loopback_of(peer), put_touch::read, &answer};
    EXPECT_LT(answer, 0) << "nothing waits on the writer's socket: its read must answer that it would block";
    EXPECT_NE(answer, qb::io::ErrDatagramDropped);
    EXPECT_EQ(writer.dropped_reads(), 0u);
    EXPECT_EQ(writer.pendingWrite(), queued_size_of(2)) << "an expression whose put made a read that would block is not one datagram";
    // a datagram waits now, and the read has no room for it: taken off the socket, dropped, counted -- not delivered
    ASSERT_EQ(peer.transport().write("r", 1, writer_at), 1);
    ASSERT_GT(qb::io::socket::handle_read_ready(writer.transport().native_handle(), 2000ms), 0) << "no datagram waits on the writer";
    writer.set_max_read_buffer_size(0);
    answer = 0;
    writer << std::string_view("b") << TouchesFromItsPut{&writer, nullptr, loopback_of(peer), put_touch::read, &answer};
    EXPECT_EQ(answer, qb::io::ErrDatagramDropped) << "the put's read did not drop the datagram it had no room for";
    EXPECT_EQ(writer.dropped_reads(), 1u);
    EXPECT_EQ(writer.pendingWrite(), 2u * queued_size_of(2))
        << "an expression whose put made a read that dropped a datagram is not one datagram";
    drains_to(writer, peer, {"ax", "bx"}, "expressions whose puts read their own transport and were delivered nothing");
    EXPECT_EQ(writer.dropped_writes(), 0u);
    EXPECT_EQ(writer.disconnected_events, 0u);
}

#if defined(__linux__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
/// Bound AF_UNIX sockets that ask a server for 4 KiB answers ("big") and never read them: what they hold stays charged
/// to the server, until its socket reads unwritable -- Linux reports an AF_UNIX datagram socket writable only under a
/// quarter of its send buffer charged, while its sends succeed up to the whole. Ten answers a holder at most (a socket
/// not connected to its sender holds net.unix.max_dgram_qlen + 1 datagrams, 11 by default), sixteen holders.
struct holders {
    explicit holders(std::string name)
        : prefix(std::move(name)) {}
    void
    charge(Server &server, qb::io::endpoint const &server_at) {
        const int fd = server.transport().native_handle();
        for (int h = 0; h < 16 && reported_writable(fd); ++h) {
            paths.push_back(std::make_unique<unix_path>(prefix + "-" + std::to_string(h)));
            sockets.push_back(std::make_unique<qb::io::udp::socket>());
            ASSERT_EQ(sockets.back()->bind_un(paths.back()->path), 0);
            for (int i = 0; i < 10 && reported_writable(fd); ++i) {
                const std::size_t asked = server.received.size();
                ASSERT_EQ(sockets.back()->write("big", 3, server_at), 3);
                ASSERT_TRUE(pump_until([&] {
                    return (server.received.size() > asked && server.pendingWrite() == 0u) || server.disconnected_events > 0;
                })) << "an answer to a holder neither left nor was dropped";
            }
        }
    }
    std::string                                       prefix;
    std::vector<std::unique_ptr<unix_path>>           paths;
    std::vector<std::unique_ptr<qb::io::udp::socket>> sockets;
};

/// A protocol of `Server` whose END publishes: destroyed once `armed`, it queues `word` for `to` and tells its server
/// as `how` says -- what the destructor of a retired protocol asks of its component, the dispatch flag raised.
class PublishesAsItEnds : public WholeDatagram<Server> {
public:
    enum class by { ready_to_write, publish, start };

    using WholeDatagram<Server>::WholeDatagram;

    ~PublishesAsItEnds() override {
        if (!armed)
            return;
        if (how == by::publish) {
            _io.setDestination(to);
            _io << std::string_view(word);
            return;
        }
        static_cast<void>(_io.publish_to(to, word.data(), word.size()));
        if (how == by::ready_to_write)
            _io.ready_to_write();
        else
            _io.start();
    }

    bool             armed = false;
    by               how   = by::ready_to_write;
    qb::io::endpoint to;
    std::string      word;
};

/// Reads every datagram `s` holds now, in order.
inline std::vector<std::string>
drain(qb::io::udp::socket &s) {
    std::vector<std::string> got;
    char                     buffer[8192];
    qb::io::endpoint         from;
    while (qb::io::socket::handle_read_ready(s.native_handle(), 1ms) > 0) {
        const int n = s.read(buffer, sizeof(buffer), from);
        if (n < 0)
            break;
        got.emplace_back(buffer, static_cast<std::size_t>(n));
    }
    return got;
}
#endif

/// A socket type that shows no `release_handle()` -- `native_handle()` and `close()` alone --, as the transport of an
/// application's datagram object may: what `detail::end_transport()` is handed -- an object's
/// `transport()` -- for such an object, whose class, not this type, declares the datagram trait.
class SocketWithoutRelease {
public:
    explicit SocketWithoutRelease(qb::io::udp::socket &&socket) noexcept
        : _socket(std::move(socket)) {}

    [[nodiscard]] socket_type
    native_handle() const noexcept {
        return _socket.native_handle();
    }
    void
    close() noexcept {
        _socket.close();
    }

private:
    qb::io::udp::socket _socket;
};

/// A transport that can give its descriptor away: what `detail::end_transport()` asks before it hands one over.
template <typename Transport>
concept gives_its_descriptor_away = requires(Transport &transport) { transport.release_handle(); };

/// Where a socket is: its port for an IP family -- whatever address it is bound to, or a datagram it sent is read from
/// --, its path for AF_UNIX. A socket opened anew and bound to the same port, or to the same path, is there too: what
/// tells the SAME socket is `identity_of()`.
[[nodiscard]] inline std::string
where_is(qb::io::endpoint const &at) {
    return at.af() == AF_UNIX ? at.to_string() : std::to_string(at.port());
}

/// Where the last datagram `peer` read was sent from (`where_is()`).
[[nodiscard]] inline std::string
where_it_came_from(qb::io::transport::udp &peer) {
    return where_is(peer.getSource());
}

/// The IP_TTL an IP socket is given before its object ends (`mark_as_kept()`): no system's default -- 64 on macOS
/// (measured) and Linux, 128 on Windows --, so a socket opened anew reads another one.
constexpr int kKeptTtl = 7;

/// What tells the SAME socket from any other, however the other was made: where it is
/// (`where_is()`), which a socket opened anew and bound again to that port or path shares; for an IP socket, the IP_TTL
/// set on it before the end (`mark_as_kept()`), which one opened anew does not have; and on POSIX its inode (`fstat()`),
/// which no other open socket shares, where the system gives one -- an AF_UNIX socket on macOS (an IP one's is 0 there,
/// measured), every socket on Linux (read) --; none on Windows.
struct socket_identity {
    std::string        where;
    int                ttl   = -1; ///< IP_TTL; -1 for AF_UNIX
    unsigned long long inode = 0;  ///< 0 where the system gives none

    friend bool operator==(socket_identity const &, socket_identity const &) = default;
    friend std::ostream &
    operator<<(std::ostream &os, socket_identity const &id) {
        return os << "{at " << id.where << ", IP_TTL " << id.ttl << ", inode " << id.inode << "}";
    }
};

/// The identity of the socket `handle`, bound at `local`.
[[nodiscard]] inline socket_identity
identity_of(socket_type handle, qb::io::endpoint const &local) {
    socket_identity id;
    id.where = where_is(local);
    if (local.af() != AF_UNIX) {
        int ttl = -1;
        if (qb::io::socket::get_optval(handle, IPPROTO_IP, IP_TTL, ttl) == 0)
            id.ttl = ttl;
    }
#ifndef _WIN32
    struct stat st{};
    if (::fstat(handle, &st) == 0)
        id.inode = static_cast<unsigned long long>(st.st_ino);
#endif
    return id;
}

/// The identity of `object`'s socket.
template <typename Object>
[[nodiscard]] socket_identity
identity_of(Object &object) {
    return identity_of(object.transport().native_handle(), object.transport().local_endpoint());
}

/// Gives the IP socket `handle` the IP_TTL `identity_of()` reads back (`kKeptTtl`); nothing to an AF_UNIX one.
inline void
mark_as_kept(socket_type handle) {
    if (qb::io::socket::local_endpoint(handle).af() != AF_UNIX) {
        ASSERT_EQ(qb::io::socket::set_optval(handle, IPPROTO_IP, IP_TTL, kKeptTtl), 0) << "error " << qb::io::socket::get_last_errno();
    }
}

/// What a read of `handle` would meet now, without waiting: `poll(POLLIN)`'s revents on POSIX, 0 for nothing; on Windows
/// whether `select()` -- what qb's `handle_read_ready()` asks -- reports it readable. A socket shut for receiving
/// reports a read with nothing sent to it, for ever: an end of file on macOS (POLLIN|POLLHUP on a connected one,
/// measured), EPOLLIN|EPOLLRDHUP from `datagram_poll()` on Linux, connected or not (read).
/// Windows: what select() reports for a socket shut for receiving is not measured.
[[nodiscard]] inline int
readable_now(socket_type handle) {
#ifdef _WIN32
    return qb::io::socket::handle_read_ready(handle, qb::duration::zero()) > 0 ? 1 : 0;
#else
    pollfd own{handle, POLLIN, 0};
    return ::poll(&own, 1, 0) > 0 ? own.revents : 0;
#endif
}

/// `peer` answers "back" to where the last datagram it read came from -- the socket `object` kept, started again on it
/// -- and `object` reads that answer, and nothing else, ending no more; then, nothing queued at it, its socket reports
/// nothing to read: not shut for receiving (Linux reads a datagram on a
/// UDP socket shut for receiving, read, and only `readable_now()` tells it there).
template <typename Object>
void
reads_its_peers_answer(Object &object, qb::io::transport::udp &peer) {
    const std::size_t        ends     = object.disconnected_events;
    std::vector<std::string> expected = object.received;
    expected.emplace_back("back");
    ASSERT_NE(peer.publish_to(peer.getSource(), "back", 4), nullptr);
    ASSERT_EQ(peer.write(), 4) << "error " << qb::io::socket::get_last_errno();
    EXPECT_TRUE(pump_until([&] { return object.received.size() >= expected.size() || object.disconnected_events > ends; }, 1000ms))
        << "the object read nothing on the socket it kept";
    pump_for(50ms); // what would follow the answer, had anything else come
    EXPECT_EQ(object.received, expected) << "the object did not read its peer's answer, alone, on the socket it kept";
    EXPECT_EQ(object.disconnected_events, ends) << "the object ended as it read on the socket it kept";
    EXPECT_EQ(readable_now(object.transport().native_handle()), 0)
        << "nothing is queued at the socket the object kept, and it reports a read: shut for receiving";
}

/// The system error an object ends with when its loop killed its watcher (`detail::killed_by_its_loop()`): ENOMEM,
/// WSAENOBUFS on Windows -- never the would-block its read left.
#ifdef _WIN32
inline constexpr int kKilledWatcherError = WSAENOBUFS;
#else
inline constexpr int kKilledWatcherError = ENOMEM;
#endif

} // namespace datagram_own_errors_test

using namespace datagram_own_errors_test;

#if QB_DATAGRAM_CASES == 1 // datagram-own-errors: from here to the publish expression, and the file's last section

// ---- the read: a datagram is taken whole, or dropped -- never truncated ----------------------------------------------

// The largest UDP payload is an IPv6 datagram's, 65527 octets: read whole. Red before: Linux and macOS read 65507 of
// them, the rest lost; Windows refused the read (WSAEMSGSIZE).
TEST(UdpDatagramOwnErrors, AnIpv6DatagramOfTheLargestUdpPayloadIsReadWhole) {
    if (!ipv6_loopback_available())
        GTEST_SKIP() << "IPv6 loopback (::1) is not available on this host";
    static_assert(qb::io::udp::socket::MaxReceivedDatagramSize == 65527, "the largest UDP payload: 65535 less the 8-octet header");

    qb::io::transport::udp receiver;
    ASSERT_TRUE(receiver.transport().init(AF_INET6));
    ASSERT_EQ(receiver.transport().bind_v6(0, "::1"), 0);
    ASSERT_EQ(receiver.transport().set_buffer_size(1u << 20), 0);
    qb::io::udp::socket sender;
    ASSERT_NO_FATAL_FAILURE(open_sender(sender, AF_INET6));

    const auto payload = pattern(qb::io::udp::socket::MaxReceivedDatagramSize);
    if (sender.write(payload.data(), payload.size(), qb::io::endpoint().as_in("::1", receiver.transport().local_endpoint().port()))
        != static_cast<int>(payload.size()))
        GTEST_SKIP() << "this host sends no 65527-octet IPv6 datagram (error " << qb::io::socket::get_last_errno() << ")";

    ASSERT_EQ(read_within(receiver), static_cast<int>(payload.size())) << "the datagram was not read whole";
    ASSERT_EQ(receiver.pendingRead(), payload.size());
    EXPECT_EQ(std::string_view(receiver.in().begin(), receiver.pendingRead()), payload);
    EXPECT_EQ(receiver.getSource().port(), sender.local_endpoint().port());
}

// A datagram longer than the room left under the cap is taken off the socket and dropped: the read says so with
// ErrDatagramDropped and counts it, the source and the reply target stay the last delivered datagram's, and a datagram
// that fills the room exactly is read. Red before: ErrBufferLimitExceeded, which the async components turn into the
// object's end, and the source moved to the dropped datagram's sender.
TEST(UdpDatagramOwnErrors, ADatagramLongerThanTheRoomUnderTheCapIsDroppedAndMovesNothing) {
    qb::io::transport::udp receiver;
    ASSERT_NO_FATAL_FAILURE(open_receiver(receiver));
    receiver.set_max_read_buffer_size(16);
    const qb::io::endpoint to = loopback_of(receiver);

    qb::io::transport::udp first;
    ASSERT_NO_FATAL_FAILURE(open_receiver(first));
    qb::io::udp::socket second;
    ASSERT_NO_FATAL_FAILURE(open_sender(second, AF_INET));

    ASSERT_EQ(first.transport().write("hello", 5, to), 5);
    ASSERT_EQ(read_within(receiver), 5);
    const qb::io::transport::udp::identity first_sender = receiver.getSource();
    ASSERT_EQ(first_sender.port(), first.transport().local_endpoint().port());

    const auto too_long = pattern(32);
    ASSERT_EQ(second.write(too_long.data(), too_long.size(), to), 32);
    EXPECT_EQ(read_within(receiver), qb::io::ErrDatagramDropped) << "a datagram past the room under the cap must be dropped";
    EXPECT_EQ(qb::io::socket::get_last_errno(), EMSGSIZE);
    EXPECT_EQ(receiver.dropped_reads(), 1u);
    EXPECT_EQ(receiver.pendingRead(), 5u) << "a dropped datagram adds nothing";
    EXPECT_TRUE(receiver.getSource() == first_sender) << "a dropped datagram's sender became the source";
    ASSERT_NE(receiver.publish("r", 1), nullptr);
    ASSERT_EQ(receiver.write(), 1);
    EXPECT_EQ(read_within(first, 1000ms), 1) << "a dropped datagram's sender became the reply target";

    const auto exact = pattern(11); // the room left: 16 less the 5 kept
    ASSERT_EQ(first.transport().write(exact.data(), exact.size(), to), 11);
    EXPECT_EQ(read_within(receiver), 11) << "a datagram that fills the room exactly is read";
    EXPECT_EQ(receiver.pendingRead(), 16u);
}

// A read that would block leaves the source as the last datagram made it: recvfrom set the endpoint's length from
// `addrlen` though the kernel wrote none -- sizeof(endpoint), no address's --, so the source no longer compared equal to
// its own sender (its hash and its equality read past the address). Red before, on the socket and on the transport.
TEST(UdpDatagramOwnErrors, AReadThatWouldBlockLeavesTheSenderAsItWas) {
    qb::io::udp::socket socket;
    ASSERT_EQ(socket.bind_v4(0, "127.0.0.1"), 0);
    ASSERT_EQ(socket.set_nonblocking(true), 0);

    const qb::io::endpoint known = qb::io::endpoint().as_in("127.0.0.1", 4242);
    qb::io::endpoint       peer  = known;
    char                   buffer[16];
    ASSERT_LT(socket.read(buffer, sizeof(buffer), peer), 0);
    ASSERT_TRUE(qb::io::socket::not_recv_error(qb::io::socket::get_last_errno())) << "the empty socket's read must would-block";
    EXPECT_EQ(peer.len(), known.len()) << "a read that would block rewrote the endpoint's length";
    EXPECT_TRUE(qb::io::transport::udp::identity(peer) == qb::io::transport::udp::identity(known));

    qb::io::transport::udp receiver;
    ASSERT_NO_FATAL_FAILURE(open_receiver(receiver));
    qb::io::udp::socket sender;
    ASSERT_NO_FATAL_FAILURE(open_sender(sender, AF_INET));
    ASSERT_EQ(sender.write("x", 1, loopback_of(receiver)), 1);
    ASSERT_EQ(read_within(receiver), 1);
    const qb::io::transport::udp::identity source = receiver.getSource();

    ASSERT_EQ(receiver.transport().set_nonblocking(true), 0);
    ASSERT_LT(receiver.read(), 0);
    ASSERT_TRUE(qb::io::socket::not_recv_error(qb::io::socket::get_last_errno()));
    EXPECT_EQ(receiver.getSource().len(), source.len()) << "a read that would block rewrote the source's length";
    EXPECT_TRUE(receiver.getSource() == source) << "the source no longer equals its own sender";
}

#ifndef _WIN32
// A connected socket -- one converted from a generic socket -- reports an earlier send's ICMP port unreachable at its next
// read (ECONNREFUSED): that report is the earlier datagram's, not the socket's. Red before: the read failed with
// ECONNREFUSED, which the async components took for the socket's end.
TEST(UdpDatagramOwnErrors, AConnectedSocketsReportOfAnEarlierSendIsDropped) {
    const auto closed = closed_port_v4();
    ASSERT_NE(closed, 0);
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(qb::io::endpoint().as_in("127.0.0.1", closed)), 0);
    qb::io::transport::udp receiver;
    receiver.transport() = qb::io::udp::socket(std::move(generic));
    ASSERT_EQ(::send(receiver.transport().native_handle(), "lost", 4, 0), 4);
    const int first = read_within(receiver);
    if (first == kNeverReady)
        GTEST_SKIP() << "no port unreachable came back for a closed loopback port: the case proves nothing here";
    EXPECT_EQ(first, qb::io::ErrDatagramDropped) << "a connected socket's report of an earlier send is not the socket's";
    EXPECT_EQ(receiver.dropped_reads(), 1u);
}
#endif

// A connected socket -- one converted from a generic socket -- sends a datagram whose destination was never set to its
// peer: an empty destination names no address. Red before on Linux and on macOS, measured (macOS: a red branch of qb's
// lane): it was passed as an address of length 0, refused (EINVAL; XNU's getsockaddr refuses a length under 2).
// Winsock sent it to the peer before too (measured).
TEST(UdpDatagramOwnErrors, AConnectedSocketSendsToItsPeerWhenNoDestinationIsSet) {
    qb::io::transport::udp peer;
    ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(loopback_of(peer)), 0);
    qb::io::transport::udp sender;
    sender.transport() = qb::io::udp::socket(std::move(generic));
    ASSERT_NE(sender.publish("x", 1), nullptr); // no destination set: the empty one
    EXPECT_EQ(sender.write(), 1) << "an empty destination did not name the connected peer";
    EXPECT_EQ(read_within(peer, 1000ms), 1);
}

// A connected socket answers what it read: the reply target is the datagram's source, its peer, named. Red before on
// macOS and the BSDs, whose connected socket refuses any destination named (EISCONN): the first answer ended the object.
// Linux and Windows send to the one named.
TEST(UdpDatagramOwnErrors, AConnectedSocketAnswersTheSourceOfWhatItRead) {
    qb::io::transport::udp peer;
    ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(loopback_of(peer)), 0);
    qb::io::transport::udp connected;
    connected.transport() = qb::io::udp::socket(std::move(generic));
    const auto local      = connected.transport().local_endpoint();
    ASSERT_NE(local.port(), 0);

    ASSERT_EQ(peer.transport().write("ask", 3, qb::io::endpoint().as_in("127.0.0.1", local.port())), 3);
    ASSERT_EQ(read_within(connected), 3);
    ASSERT_NE(connected.publish("answer", 6), nullptr); // to the reply target: the source, named
    EXPECT_EQ(connected.write(), 6) << "the answer to the connected peer was refused, error " << qb::io::socket::get_last_errno();
    EXPECT_EQ(connected.dropped_writes(), 0u);
    EXPECT_EQ(read_within(peer, 1000ms), 6);
    EXPECT_EQ(std::string_view(peer.in().begin(), peer.pendingRead()), "answer");
}

// The same over IPv6 (::1): on macOS and the BSDs the answer is refused named (EISCONN), and the source recvfrom()
// named is the peer getpeername() names by family, port, address and scope -- never by the whole sockaddr_in6, whose
// sin6_flowinfo neither call promises. Where a named destination is refused, the peer's address and port named with
// ANOTHER scope are another destination: never sent to the peer (held by a mutant that ignores the scope).
TEST(UdpDatagramOwnErrors, AConnectedIpv6SocketAnswersTheSourceOfWhatItRead) {
    if (!ipv6_loopback_available())
        GTEST_SKIP() << "IPv6 loopback (::1) is not available on this host";
    qb::io::transport::udp peer;
    ASSERT_TRUE(peer.transport().init(AF_INET6));
    ASSERT_EQ(peer.transport().bind_v6(0, "::1"), 0);
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_INET6, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(qb::io::endpoint().as_in("::1", peer.transport().local_endpoint().port())), 0);
    qb::io::transport::udp connected;
    connected.transport() = qb::io::udp::socket(std::move(generic));
    const auto local      = connected.transport().local_endpoint();
    ASSERT_NE(local.port(), 0);

    ASSERT_EQ(peer.transport().write("ask", 3, qb::io::endpoint().as_in("::1", local.port())), 3);
    ASSERT_EQ(read_within(connected), 3);
    ASSERT_NE(connected.publish("answer", 6), nullptr); // to the reply target: the source, named
    EXPECT_EQ(connected.write(), 6) << "the answer to the connected peer was refused, error " << qb::io::socket::get_last_errno();
    EXPECT_EQ(connected.dropped_writes(), 0u);
    EXPECT_EQ(read_within(peer, 1000ms), 6);
    EXPECT_EQ(std::string_view(peer.in().begin(), peer.pendingRead()), "answer");

#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__)
    // The refusal of a named destination comes before any look at its scope: udp6_output() answers EISCONN once its
    // port is not 0 (measured on macOS, qb's lane, 2026-12-02): dropped, and nothing reaches the peer.
    qb::io::endpoint elsewhere = connected.getSource();
    elsewhere.in6_.sin6_scope_id += 1;
    ASSERT_NE(connected.publish_to(elsewhere, "scoped", 6), nullptr);
    const int ret   = connected.write();
    const int error = qb::io::socket::get_last_errno();
    EXPECT_EQ(ret, qb::io::ErrDatagramDropped) << "a datagram named to the peer's address with another scope: error " << error;
    EXPECT_EQ(error, EISCONN);
    EXPECT_EQ(connected.dropped_writes(), 1u);
    EXPECT_EQ(read_within(peer, 200ms), kNeverReady) << "a datagram named with another scope reached the connected peer";
#endif
}

// A connected socket sends a datagram named to ANOTHER destination: never to its peer. Linux and Windows send it to the
// one named; macOS and the BSDs refuse it (EISCONN) and drop it -- only a datagram named to the peer goes there unnamed
// (nothing held the comparison that tells them apart). Another port of the peer's address first, then the peer's PORT
// at another address (127.0.0.2): the address is compared, never the port alone (held by a mutant).
TEST(UdpDatagramOwnErrors, AConnectedSocketNeverSendsToItsPeerWhatWasNamedToAnother) {
    qb::io::transport::udp peer;
    ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
    qb::io::transport::udp other;
    ASSERT_NO_FATAL_FAILURE(open_receiver(other));
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(loopback_of(peer)), 0);
    qb::io::transport::udp connected;
    connected.transport() = qb::io::udp::socket(std::move(generic));

    ASSERT_NE(connected.publish_to(loopback_of(other), "elsewhere", 9), nullptr);
    const int ret = connected.write();
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__)
    EXPECT_EQ(ret, qb::io::ErrDatagramDropped) << "error " << qb::io::socket::get_last_errno();
    EXPECT_EQ(connected.dropped_writes(), 1u);
#else
    EXPECT_EQ(ret, 9) << "error " << qb::io::socket::get_last_errno();
    EXPECT_EQ(read_within(other, 1000ms), 9) << "the datagram never reached the destination it named";
#endif
    EXPECT_EQ(read_within(peer, 200ms), kNeverReady) << "a datagram named to another destination reached the connected peer";

    const auto at_another_address = qb::io::endpoint().as_in("127.0.0.2", peer.transport().local_endpoint().port());
    ASSERT_NE(connected.publish_to(at_another_address, "elsewhere", 9), nullptr);
    const int second = connected.write();
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__)
    EXPECT_EQ(second, qb::io::ErrDatagramDropped) << "error " << qb::io::socket::get_last_errno();
    EXPECT_EQ(connected.dropped_writes(), 2u);
#else
    // Sent to the one named, where nothing listens, or refused for it: that datagram's alone either way.
    EXPECT_TRUE(second == 9 || second == qb::io::ErrDatagramDropped)
        << "write() answered " << second << ", error " << qb::io::socket::get_last_errno();
#endif
    EXPECT_EQ(read_within(peer, 200ms), kNeverReady) << "a datagram named to the peer's port at another address reached the peer";
}

#if !defined(_WIN32) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// A server on one end of a socket pair answers the other end. An unbound AF_UNIX socket has no address: Linux reports
// its datagrams with no sender at all -- the answer's destination is empty, and goes to the connected peer --; XNU and
// the BSDs report the nameless address they give every unbound socket (sun_noname), refuse it named to a connected
// socket (EISCONN), and report the same for the peer: it names the peer of a socket bound to no path itself. Red on
// macOS alone: before QB-1284 that refusal ended the object, and under a rule that refuses every nameless destination
// every answer is dropped (held by the mutant whose nameless destination never names the peer).
TEST(UdpDatagramOwnErrors, AServerOnOneEndOfASocketPairAnswersTheOther) {
    int pair[2] = {-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_DGRAM, 0, pair), 0) << "errno " << errno;
    descriptors    raw;
    const int      other = raw.add(pair[1]);
    qb::io::socket generic(pair[0]);
    qb::io::async::init();
    {
        Server server;
        server.transport() = qb::io::udp::socket(std::move(generic));
        server.start();
        ASSERT_EQ(::send(other, "reply", 5, 0), 5);

        char buffer[16] = {};
        int  got        = 0;
        EXPECT_TRUE(pump_until([&] {
            if (qb::io::socket::handle_read_ready(other, 1ms) > 0)
                got = static_cast<int>(::recv(other, buffer, sizeof(buffer), 0));
            return got != 0 || server.dropped_writes() > 0 || server.disconnected_events > 0;
        })) << "the pair's other end was neither answered nor its answer dropped";
        EXPECT_EQ(got, 4) << "the server did not answer the other end of its socket pair";
        EXPECT_EQ(std::string_view(buffer, 4), "pong");
        EXPECT_EQ(server.dropped_writes(), 0u);
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();
}

// A datagram object connected to an AF_UNIX peer names it by its path whatever length that path was bound with, and
// whatever length it is named with: the path is a C string, which is how the system resolves it. A server bound with
// the whole of a sockaddr_un -- what a program that is not written with qb passes -- is the peer of a socket that
// names it through `endpoint::as_un()`, and the other way round. macOS and the BSDs refuse a destination named to a
// connected socket (EISCONN) and report the peer's address as bind() was passed it: compared with their lengths the
// two addresses were two names, the datagram was not its peer's, and every one named to it was dropped. Red on macOS
// alone, on qb's macOS lane: Linux sends to the one named, and meets the same comparison only for a peer that is full
// -- the padded shapes of the case that waits for it. Held by the mutant that compares a path with its length.
TEST(UdpDatagramOwnErrors, AConnectedAfUnixObjectNamesItsPeerWhateverLengthItsPathIsPassedWith) {
    for (const path_length bound : {path_length::with_nul, path_length::whole_sockaddr, path_length::sun_len}) {
        for (const path_length named : {path_length::with_nul, path_length::whole_sockaddr, path_length::sun_len}) {
            SCOPED_TRACE(std::string("bound with ") + to_text(bound) + ", named with " + to_text(named));
            unix_path   peer_path{"len-peer"};
            descriptors raw;
            const int   peer = raw.add(::socket(AF_UNIX, SOCK_DGRAM, 0));
            ASSERT_GE(peer, 0) << "errno " << errno;
            const qb::io::endpoint bound_at = unix_address(peer_path.path, bound);
            ASSERT_EQ(::bind(peer, &bound_at.sa_, bound_at.len()), 0) << "errno " << errno;
            qb::io::socket generic;
            ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
            ASSERT_EQ(generic.connect(bound_at), 0) << "errno " << errno;
            qb::io::transport::udp object;
            object.transport() = qb::io::udp::socket(std::move(generic));

            const qb::io::endpoint named_at = unix_address(peer_path.path, named);
            ASSERT_NE(object.publish_to(named_at, "sent", 4), nullptr);
            const int ret   = object.write();
            const int error = qb::io::socket::get_last_errno();
            EXPECT_EQ(ret, 4) << "a datagram named to the object's own peer was not sent, error " << error;
            EXPECT_EQ(object.dropped_writes(), 0u) << "a datagram named to the object's own peer was dropped";
            // No check of a pair ends the case: a red names EVERY pair that fails, each under its trace -- the first
            // alone while this one was fatal. The peer is read only when it has something to read.
            char       buffer[8] = {};
            const bool sent      = qb::io::socket::handle_read_ready(peer, 1000ms) > 0;
            EXPECT_TRUE(sent) << "the peer was sent nothing";
            if (sent) {
                EXPECT_EQ(static_cast<int>(::recv(peer, buffer, sizeof(buffer), 0)), 4);
                EXPECT_EQ(std::string_view(buffer, 4), "sent");
            }
        }
    }
}
#endif

#if (defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__)) \
    && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// A socket pair's end BOUND to a path hears a third socket, which an unbound one never does; that third socket,
// unbound, is as nameless as the pair's other end. The answer to it is refused (EISCONN, a destination named to a
// connected socket) and must not go to the pair instead: a nameless destination names the peer only for a socket that
// is bound to no path itself. Dropped, counted, and the pair's other end reads nothing. macOS and the
// BSDs only: on Linux a connected AF_UNIX datagram socket hears its peer alone -- the third socket's send is refused
// (EPERM).
TEST(UdpDatagramOwnErrors, ABoundEndOfASocketPairNeverAnswersItsPairForAThirdSocket) {
    unix_path at{"pair-bound"};
    int       pair[2] = {-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_DGRAM, 0, pair), 0) << "errno " << errno;
    descriptors            raw;
    const int              other = raw.add(pair[1]);
    qb::io::socket         generic(pair[0]);
    const qb::io::endpoint name = at.endpoint();
    ASSERT_EQ(::bind(generic.native_handle(), &name.sa_, name.len()), 0) << "errno " << errno;
    const int third = raw.add(::socket(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_GE(third, 0);
    qb::io::async::init();
    {
        Server server;
        server.transport() = qb::io::udp::socket(std::move(generic));
        server.start();
        ASSERT_EQ(::sendto(third, "reply", 5, 0, &name.sa_, name.len()), 5) << "errno " << errno;

        ASSERT_TRUE(pump_until([&] { return !server.received.empty() || server.disconnected_events > 0; }))
            << "the bound end never heard the third socket";
        EXPECT_TRUE(pump_until([&] { return server.pendingWrite() == 0u || server.disconnected_events > 0; }, 2000ms));
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
        EXPECT_EQ(server.dropped_writes(), 1u) << "the answer to a third, unbound socket was not dropped";
        EXPECT_LE(qb::io::socket::handle_read_ready(other, 200ms), 0) << "the answer to a third socket reached the pair's other end";
    }
    qb::io::async::listener::current.clear();
}
#endif

#if defined(__APPLE__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// A sender no endpoint holds -- XNU binds an AF_UNIX path past sun_path, up to SOCK_MAXADDRLEN, reports its whole
// length and copies what fits -- is never delivered. Cut to what an endpoint holds, its address would name whatever
// is bound at that prefix: two such senders would be one identity, an answer would go to a stranger, and nothing
// would NUL-terminate the path inside the endpoint. Its datagram is taken off the socket and dropped, counted, and
// neither the source nor what is buffered moves; the next sender, of a path an endpoint holds, is delivered (held
// by the mutant that delivers it cut). Red before QB-1284: the source kept the length reported, past its storage.
TEST(UdpDatagramOwnErrors, ASenderAnEndpointCannotHoldIsDroppedNotDelivered) {
    unix_path              at{"held-at"}, short_path{"held-short"}, long_path{"held-long", 150}; // past sun_path's 104
    qb::io::transport::udp receiver;
    ASSERT_EQ(receiver.transport().bind_un(at.path), 0);
    qb::io::udp::socket held_sender;
    ASSERT_EQ(held_sender.bind_un(short_path.path), 0);
    descriptors raw;
    const int   sender = raw.add(::socket(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_GE(sender, 0);
    alignas(sockaddr_un) unsigned char name[offsetof(sockaddr_un, sun_path) + 151] = {};
    const auto                         length = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + long_path.path.size() + 1);
    name[0]                                   = static_cast<unsigned char>(length); // sun_len
    name[1]                                   = AF_UNIX;
    std::memcpy(name + offsetof(sockaddr_un, sun_path), long_path.path.data(), long_path.path.size());
    if (::bind(sender, reinterpret_cast<const sockaddr *>(name), length) != 0) {
        const int error = errno;
        GTEST_SKIP() << "this system refused a path past sun_path (errno " << error << "): the case proves nothing here";
    }
    const qb::io::endpoint to = at.endpoint();

    ASSERT_EQ(held_sender.write("first", 5, to), 5);
    ASSERT_EQ(read_within(receiver), 5);
    const qb::io::transport::udp::identity held = receiver.getSource();
    receiver.flush(receiver.pendingRead());

    ASSERT_EQ(::sendto(sender, "x", 1, 0, &to.sa_, to.len()), 1);
    EXPECT_EQ(read_within(receiver), qb::io::ErrDatagramDropped) << "a sender no endpoint holds was delivered";
    EXPECT_EQ(qb::io::socket::get_last_errno(), ENAMETOOLONG);
    EXPECT_EQ(receiver.dropped_reads(), 1u);
    EXPECT_EQ(receiver.pendingRead(), 0u) << "nothing of it is delivered";
    EXPECT_TRUE(receiver.getSource() == held) << "the dropped datagram's sender became the source";
    EXPECT_LE(receiver.getSource().len(), sizeof(sockaddr_un)) << "the source's length passed what an endpoint holds";

    ASSERT_EQ(held_sender.write("next", 4, to), 4);
    EXPECT_EQ(read_within(receiver), 4) << "the read goes on";
    EXPECT_TRUE(receiver.getSource() == held) << "a delivered datagram's sender is the source";

    // What getsockname() and getpeername() report of such a socket is not held either: an empty endpoint, ENAMETOOLONG
    // -- and a plain read of its datagram empties its peer (no case asked them).
    qb::io::socket::set_last_errno(0);
    EXPECT_EQ(qb::io::socket::local_endpoint(sender).len(), 0u) << "getsockname()'s address no endpoint holds was kept";
    EXPECT_EQ(qb::io::socket::get_last_errno(), ENAMETOOLONG);
    const int connected = raw.add(::socket(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_GE(connected, 0);
    ASSERT_EQ(::connect(connected, reinterpret_cast<const sockaddr *>(name), length), 0) << "errno " << errno;
    qb::io::socket::set_last_errno(0);
    EXPECT_EQ(qb::io::socket::peer_endpoint(connected).len(), 0u) << "getpeername()'s address no endpoint holds was kept";
    EXPECT_EQ(qb::io::socket::get_last_errno(), ENAMETOOLONG);
    unix_path           plain_at{"held-plain"};
    qb::io::udp::socket plain;
    ASSERT_EQ(plain.bind_un(plain_at.path), 0);
    const qb::io::endpoint plain_to = plain_at.endpoint();
    ASSERT_EQ(::sendto(sender, "y", 1, 0, &plain_to.sa_, plain_to.len()), 1);
    ASSERT_GT(qb::io::socket::handle_read_ready(plain.native_handle(), 1000ms), 0);
    char             octet = 0;
    qb::io::endpoint peer  = to; // a peer the read must not leave
    EXPECT_EQ(plain.read(&octet, 1, peer), -1) << "a plain read delivered a sender no endpoint holds";
    EXPECT_EQ(qb::io::socket::get_last_errno(), ENAMETOOLONG);
    EXPECT_EQ(peer.len(), 0u) << "a plain read left its peer holding an address";

    // A path of 105 octets, bound with no NUL: XNU reports 107 octets, one past a sockaddr_un, the last of them its path's
    // -- never a NUL the system appended: not held, dropped, never delivered under its first 104 octets (the NUL test
    // had no witness; held by the mutant that cuts what is no NUL).
    unix_path long105{"held-105", 105};
    ASSERT_EQ(long105.path.size(), 105u);
    const int sender105 = raw.add(::socket(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_GE(sender105, 0);
    alignas(sockaddr_un) unsigned char name105[offsetof(sockaddr_un, sun_path) + 105] = {};
    const auto                         length105                                      = static_cast<socklen_t>(sizeof(name105));
    name105[0] = static_cast<unsigned char>(length105); // sun_len, no NUL counted
    name105[1] = AF_UNIX;
    std::memcpy(name105 + offsetof(sockaddr_un, sun_path), long105.path.data(), 105);
    if (::bind(sender105, reinterpret_cast<const sockaddr *>(name105), length105) == 0) {
        ASSERT_EQ(::sendto(sender105, "z", 1, 0, &to.sa_, to.len()), 1);
        EXPECT_EQ(read_within(receiver), qb::io::ErrDatagramDropped) << "a 105-octet path was delivered cut to 104";
        EXPECT_EQ(receiver.dropped_reads(), 2u);
        EXPECT_TRUE(receiver.getSource() == held) << "the dropped datagram's sender became the source";
    } else {
        ADD_FAILURE() << "this system refused a path of 105 octets (errno " << errno << "), where it bound one of 150";
    }
}
#endif

#if defined(__APPLE__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// An AF_UNIX peer that does not read, on macOS: XNU answers a datagram its receive buffer cannot take ENOBUFS (4096
// octets by default, the datagram freed), and the sender stays writable: retried, the answer came back at once, for
// ever, and the next peer was never answered. Dropped, counted, and the next peer answered (the ENOBUFS arm had no
// witness; red before; held by the mutant that keeps ENOBUFS).
TEST(UdpDatagramOwnErrors, AnAfUnixServerDropsTheAnswersAFullPeerRefusesOnMacOs) {
    unix_path           server_path{"enobufs-srv"}, deaf_path{"enobufs-deaf"}, next_path{"enobufs-next"};
    qb::io::udp::socket deaf, next;
    ASSERT_EQ(deaf.bind_un(deaf_path.path), 0);
    ASSERT_EQ(next.bind_un(next_path.path), 0);
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        server.start();
        const qb::io::endpoint to = server_path.endpoint();
        for (std::size_t i = 0; i < 16; ++i) {
            ASSERT_EQ(deaf.write("big1k", 5, to), 5);
            ASSERT_TRUE(pump_until([&] {
                return (server.received.size() > i && server.pendingWrite() == 0u) || server.disconnected_events > 0;
            })) << "answer "
                << i << " to the peer that does not read was neither sent nor dropped";
        }
        ASSERT_EQ(next.write("reply", 5, to), 5);
        char             buffer[16] = {};
        qb::io::endpoint from;
        int              got = 0;
        EXPECT_TRUE(pump_until(
            [&] {
                if (qb::io::socket::handle_read_ready(next.native_handle(), 1ms) > 0)
                    got = next.read(buffer, sizeof(buffer), from);
                return got != 0 || server.disconnected_events > 0;
            },
            2000ms))
            << "the next peer was never answered";
        EXPECT_EQ(got, 4);
        EXPECT_GE(server.dropped_writes(), 1u) << "no answer to the peer that does not read was refused: the case proves nothing";
        EXPECT_LT(server.dropped_writes(), 16u) << "every answer was refused: the peer's buffer took none";
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();
}

// A datagram object connected to an AF_UNIX peer whose queue is full, on macOS: dropped, counted, and the object goes
// on -- never a wait. XNU refuses every send to that peer ENOBUFS while its write filter reports the socket writable:
// measured on qb's macOS lane (2026-12-02, run 46975270465), a socket pair's end and a socket connected one way alike,
// full after 7 datagrams of 512 octets, the filter fired ~40000 times in 200 ms and every send then was refused; once
// the peer read one, the next send was taken. A wait for writability would spin a core: the wait for a connected peer
// is Linux's alone (the measure turned into this assertion). Its datagrams go with no destination, to the peer the
// socket is connected to -- the path that kept ENOBUFS as the socket's own and spun (red before; held by two mutants:
// ENOBUFS kept, an empty destination never an AF_UNIX one). The third shape is a socket BOUND to a path past sun_path
// before it connects: its own address is one no endpoint holds, so its family is read from the system whole -- asked
// through local_endpoint(), which answers no address for it, the socket was not an AF_UNIX one, and its peer's ENOBUFS
// was kept and retried at a full core (a mutant that asks it so passed every case before this shape).
TEST(UdpDatagramOwnErrors, AnAfUnixObjectConnectedToAFullPeerDropsOnMacOsNeverSpins) {
    enum class shape { pair, one_way, one_way_bound_past_sun_path };
    for (const shape how : {shape::pair, shape::one_way, shape::one_way_bound_past_sun_path}) {
        SCOPED_TRACE(how == shape::pair      ? "a socket pair's end"
                     : how == shape::one_way ? "a socket connected one way"
                                             : "a socket bound past sun_path, connected one way");
        descriptors fds;
        unix_path   peer_path{how == shape::pair ? "full-pair" : "full-peer"}, own_path{"full-own", 150}; // past sun_path's 104
        int         ends[2] = {-1, -1};
        if (how == shape::pair) {
            ASSERT_EQ(::socketpair(AF_UNIX, SOCK_DGRAM, 0, ends), 0) << "errno " << errno;
        } else {
            ends[0] = ::socket(AF_UNIX, SOCK_DGRAM, 0);
            ends[1] = ::socket(AF_UNIX, SOCK_DGRAM, 0);
        }
        qb::io::socket generic(ends[0]); // the object's end, owned from here on
        const int      peer = fds.add(ends[1]);
        ASSERT_TRUE(generic.is_open());
        ASSERT_GE(peer, 0);
        if (how != shape::pair) {
            const qb::io::endpoint at = peer_path.endpoint();
            ASSERT_EQ(::bind(peer, &at.sa_, at.len()), 0) << "errno " << errno;
            if (how == shape::one_way_bound_past_sun_path) {
                alignas(sockaddr_un) unsigned char name[offsetof(sockaddr_un, sun_path) + 151] = {};
                const auto                         length = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + own_path.path.size() + 1);
                name[0]                                   = static_cast<unsigned char>(length); // sun_len
                name[1]                                   = AF_UNIX;
                std::memcpy(name + offsetof(sockaddr_un, sun_path), own_path.path.data(), own_path.path.size());
                ASSERT_EQ(::bind(generic.native_handle(), reinterpret_cast<const sockaddr *>(name), length), 0)
                    << "this system refused a path past sun_path, errno " << errno;
                ASSERT_EQ(qb::io::socket::local_endpoint(generic.native_handle()).len(), 0u)
                    << "an endpoint holds this socket's own address: the shape proves nothing";
            }
            ASSERT_EQ(generic.connect(at), 0) << "errno " << errno;
        }
        qb::io::async::init();
        {
            OutputOnly              writer;
            qb::io::transport::udp &datagrams = writer; // its queue: publish() without a destination, the connected peer
            writer.transport()                = qb::io::udp::socket(std::move(generic));
            ASSERT_EQ(writer.transport().set_nonblocking(true), 0);
            // filled with datagrams of the size of the ones asserted, 512 octets: XNU counts what a datagram takes
            // of the peer's buffer -- a smaller one still fits where 512 octets were refused --, and a peer full of
            // these reports its sender writable while it refuses it (the measure above); one full of tiny datagrams
            // reports nothing
            const std::string chunk(512, 'm'), held(512, 'h'), next(512, 'n');
            int               sent = 0;
            while (sent < 10000
                   && ::send(writer.transport().native_handle(), chunk.data(), chunk.size(), 0) == static_cast<ssize_t>(chunk.size()))
                ++sent;
            ASSERT_EQ(errno, ENOBUFS) << "XNU refused the full peer otherwise, after " << sent << " datagrams: the case's premise moved";

            ASSERT_NE(datagrams.publish(held.data(), held.size()), nullptr); // to its peer: no destination, the connected one
            writer.start();
            const std::size_t writes = writer.writes;
            const auto        until  = steady::now() + 200ms;
            while (steady::now() < until) {
                qb::io::async::run(EVRUN_NOWAIT);
                std::this_thread::sleep_for(1ms);
            }
            EXPECT_EQ(writer.dropped_writes(), 1u) << "the datagram to a full connected peer was not dropped";
            EXPECT_LE(writer.writes - writes, 2u) << "the writer spun on a peer XNU reports writable while it refuses every send";
            EXPECT_EQ(writer.pendingWrite(), 0u);
            EXPECT_EQ(writer.disconnected_events, 0u);

            char buffer[1024];
            ASSERT_EQ(::recv(peer, buffer, sizeof(buffer), 0), static_cast<ssize_t>(chunk.size())); // the peer reads one
            ASSERT_NE(datagrams.publish(next.data(), next.size()), nullptr);
            writer.ready_to_write(); // the transport's publish queues it; the object is told to write, as its own publish would
            EXPECT_TRUE(pump_until([&] { return writer.pendingWrite() == 0u || writer.disconnected_events > 0; }, 2000ms))
                << "the object did not go on once its peer read";
            std::vector<std::string> got;
            for (ssize_t n; (n = ::recv(peer, buffer, sizeof(buffer), MSG_DONTWAIT)) >= 0;)
                got.emplace_back(buffer, static_cast<std::size_t>(n));
            ASSERT_FALSE(got.empty());
            EXPECT_EQ(got.back(), next) << "the datagram sent once the peer read never arrived";
            EXPECT_EQ(std::count(got.begin(), got.end(), held), 0) << "the dropped datagram arrived";
            EXPECT_EQ(writer.dropped_writes(), 1u);
            EXPECT_EQ(writer.disconnected_events, 0u);
        }
        qb::io::async::listener::current.clear();
    }
}
#endif

#if defined(__linux__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// Linux reports an AF_UNIX address one octet longer than a sockaddr_un for a socket bound with the whole of sun_path --
// 108 octets, none of them a NUL: the NUL it appends past the structure (unix(7), BUGS). Held at that length, the
// address is one the system itself refuses (EINVAL: longer than a sockaddr_un) -- the answer to such a sender ended the
// server before QB-1284 --, and the endpoint's hash and equality read an octet past the address. Cut by that one NUL
// the path is whole: the sender is answered, and what getsockname() and getpeername() report of its socket is held the
// same (the cut had no Linux witness; held by a mutant).
TEST(UdpDatagramOwnErrors, ASenderBoundToTheWholeOfSunPathIsHeldWholeAndAnswered) {
    unix_path server_path{"whole-srv"}, whole{"whole", sizeof(sockaddr_un::sun_path)};
    ASSERT_EQ(whole.path.size(), sizeof(sockaddr_un::sun_path));
    sockaddr_un name{};
    name.sun_family = AF_UNIX;
    std::memcpy(name.sun_path, whole.path.data(), sizeof(name.sun_path)); // the whole of sun_path: no NUL
    descriptors raw;
    const int   sender = raw.add(::socket(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_GE(sender, 0);
    ASSERT_EQ(::bind(sender, reinterpret_cast<const sockaddr *>(&name), sizeof(name)), 0) << "errno " << errno;

    const qb::io::endpoint local = qb::io::socket::local_endpoint(sender);
    EXPECT_EQ(local.af(), AF_UNIX) << "getsockname()'s answer was not held";
    EXPECT_LE(local.len(), sizeof(sockaddr_un)) << "the local address's length passed what an endpoint holds";
    EXPECT_EQ(std::string_view(local.un_.sun_path, sizeof(local.un_.sun_path)), whole.path);

    const int connected = raw.add(::socket(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_GE(connected, 0);
    ASSERT_EQ(::connect(connected, reinterpret_cast<const sockaddr *>(&name), sizeof(name)), 0) << "errno " << errno;
    const qb::io::endpoint peer = qb::io::socket::peer_endpoint(connected);
    EXPECT_EQ(peer.af(), AF_UNIX) << "getpeername()'s answer was not held";
    EXPECT_LE(peer.len(), sizeof(sockaddr_un)) << "the peer address's length passed what an endpoint holds";
    EXPECT_EQ(std::string_view(peer.un_.sun_path, sizeof(peer.un_.sun_path)), whole.path);

    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        server.start();
        const qb::io::endpoint to = server_path.endpoint();
        ASSERT_EQ(::sendto(sender, "reply", 5, 0, &to.sa_, to.len()), 5);

        char buffer[16] = {};
        int  got        = 0;
        EXPECT_TRUE(pump_until([&] {
            if (qb::io::socket::handle_read_ready(sender, 1ms) > 0)
                got = static_cast<int>(::recv(sender, buffer, sizeof(buffer), 0));
            return got != 0 || server.dropped_writes() > 0 || server.disconnected_events > 0;
        })) << "the sender was neither answered nor its answer dropped";
        EXPECT_EQ(got, 4) << "the answer to a sender bound to the whole of sun_path never came";
        EXPECT_EQ(std::string_view(buffer, 4), "pong");
        EXPECT_EQ(server.dropped_writes(), 0u) << "the answer was refused: its destination's length is none the system takes";
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
        EXPECT_LE(server.getSource().len(), sizeof(sockaddr_un)) << "the source's length passed what an endpoint holds";
        EXPECT_EQ(std::string_view(server.getSource().un_.sun_path, sizeof(sockaddr_un::sun_path)), whole.path);
    }
    qb::io::async::listener::current.clear();
}
#endif

#if defined(__linux__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// Past the largest UDP payload -- only an AF_UNIX datagram can be (macOS caps one at 2048 octets by default) -- a
// datagram is dropped, never delivered truncated, and the source stays the last delivered one's; one of the largest UDP
// payload is read whole. Red before: both were delivered as 65507 octets, as if whole.
TEST(UdpDatagramOwnErrors, ADatagramPastTheLargestUdpPayloadIsDroppedNotTruncated) {
    unix_path              at{"past-the-largest"}, a_path{"past-a"}, b_path{"past-b"};
    qb::io::transport::udp receiver;
    ASSERT_EQ(receiver.transport().bind_un(at.path), 0);
    ASSERT_EQ(receiver.transport().set_buffer_size(1u << 20), 0);
    qb::io::udp::socket a, b;
    ASSERT_EQ(a.bind_un(a_path.path), 0);
    ASSERT_EQ(b.bind_un(b_path.path), 0);
    ASSERT_EQ(b.set_buffer_size(1u << 20), 0);

    ASSERT_EQ(a.write("first", 5, at.endpoint()), 5);
    ASSERT_EQ(read_within(receiver), 5);
    const qb::io::transport::udp::identity a_identity = receiver.getSource();
    receiver.flush(receiver.pendingRead());

    const auto longest = pattern(qb::io::udp::socket::MaxReceivedDatagramSize + 1u);
    ASSERT_EQ(b.write(longest.data(), longest.size(), at.endpoint()), static_cast<int>(longest.size()));
    EXPECT_EQ(read_within(receiver), qb::io::ErrDatagramDropped) << "a datagram past the largest UDP payload must be dropped";
    EXPECT_EQ(qb::io::socket::get_last_errno(), EMSGSIZE);
    EXPECT_EQ(receiver.pendingRead(), 0u) << "nothing of it is delivered";
    EXPECT_TRUE(receiver.getSource() == a_identity) << "the dropped datagram's sender became the source";

    const auto largest = pattern(qb::io::udp::socket::MaxReceivedDatagramSize);
    ASSERT_EQ(b.write(largest.data(), largest.size(), at.endpoint()), static_cast<int>(largest.size()));
    ASSERT_EQ(read_within(receiver), static_cast<int>(largest.size())) << "the largest UDP payload is read whole";
    EXPECT_EQ(std::string_view(receiver.in().begin(), receiver.pendingRead()), largest);
    EXPECT_FALSE(receiver.getSource() == a_identity) << "a delivered datagram's sender is the source";
}
#endif

#ifdef _WIN32
// What Windows reports of one datagram on a socket that reports it -- here the ICMP port unreachable of an earlier send,
// WSAECONNRESET -- is that datagram's: the read drops it, and the next datagram is read. Red before: the read failed with
// WSAECONNRESET, which the async components took for the socket's end.
TEST(UdpDatagramOwnErrors, AnIcmpReportOfAnEarlierSendIsDroppedNotTheSocketsEnd) {
    qb::io::transport::udp receiver;
    ASSERT_NO_FATAL_FAILURE(open_receiver(receiver));
    ASSERT_NO_FATAL_FAILURE(report_port_unreachable(receiver.transport().native_handle()));
    const auto closed = closed_port_v4();
    ASSERT_NE(closed, 0);

    ASSERT_EQ(receiver.transport().write("lost", 4, qb::io::endpoint().as_in("127.0.0.1", closed)), 4);
    const int first = read_within(receiver);
    if (first == kNeverReady)
        GTEST_SKIP() << "Windows sent no port unreachable for a closed loopback port: the case proves nothing here";
    EXPECT_EQ(first, qb::io::ErrDatagramDropped) << "the port unreachable is the earlier datagram's, not the socket's";
    EXPECT_EQ(receiver.dropped_reads(), 1u);

    qb::io::udp::socket sender;
    ASSERT_NO_FATAL_FAILURE(open_sender(sender, AF_INET));
    ASSERT_EQ(sender.write("next", 4, loopback_of(receiver)), 4);
    EXPECT_EQ(read_within(receiver), 4) << "the read goes on";
}

// A `udp::socket` made from a generic socket gets what init() gives one: no ICMP report. A socket that reports them gets
// its port unreachable within the window first -- else the case proves nothing on this host and is skipped. Red before:
// the conversion left SIO_UDP_CONNRESET on, and the read failed with WSAECONNRESET.
TEST(UdpDatagramOwnErrors, AUdpSocketMadeFromAGenericSocketReportsNoPortUnreachable) {
    const auto closed = closed_port_v4();
    ASSERT_NE(closed, 0);
    const auto to = qb::io::endpoint().as_in("127.0.0.1", closed);
    {
        qb::io::udp::socket reporting;
        ASSERT_TRUE(reporting.init());
        ASSERT_EQ(reporting.bind_v4(0, "127.0.0.1"), 0);
        ASSERT_NO_FATAL_FAILURE(report_port_unreachable(reporting.native_handle()));
        ASSERT_EQ(reporting.write("lost", 4, to), 4);
        if (qb::io::socket::handle_read_ready(reporting.native_handle(), 500ms) <= 0)
            GTEST_SKIP() << "no port unreachable came back within 500 ms on this host: the window proves nothing";
    }
    for (const bool assigned : {false, true}) {
        SCOPED_TRACE(assigned ? "converting assignment" : "converting constructor");
        qb::io::socket generic;
        ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
        qb::io::udp::socket socket;
        if (assigned)
            socket = std::move(generic);
        else
            socket = qb::io::udp::socket(std::move(generic));
        ASSERT_EQ(socket.bind_v4(0, "127.0.0.1"), 0);
        ASSERT_EQ(socket.write("lost", 4, to), 4);
        if (qb::io::socket::handle_read_ready(socket.native_handle(), 500ms) > 0) {
            char             buffer[16];
            qb::io::endpoint peer;
            EXPECT_LT(socket.read(buffer, sizeof(buffer), peer), 0);
            EXPECT_NE(qb::io::socket::get_last_errno(), WSAECONNRESET) << "the converted socket reported the closed port";
        }
    }
}
#endif

// ---- the async components: one datagram never ends the object -------------------------------------------------------

// A datagram longer than the cap is dropped and the server goes on: the next one is handed over. Red before: the server
// ended (buffer_overflow) at the first.
TEST(UdpDatagramOwnErrors, AServerGoesOnAfterADatagramLongerThanItsCap) {
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.set_max_read_buffer_size(64);
        server.start();
        const qb::io::endpoint to = qb::io::endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());

        qb::io::udp::socket peer;
        ASSERT_NO_FATAL_FAILURE(open_sender(peer, AF_INET));
        const auto too_long = pattern(200);
        ASSERT_EQ(peer.write(too_long.data(), too_long.size(), to), 200);
        ASSERT_EQ(peer.write("ok", 2, to), 2);

        EXPECT_TRUE(pump_until([&] { return !server.received.empty() || server.disconnected_events > 0; }));
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended on one datagram, reason " << server.disconnect_reason;
        EXPECT_EQ(server.received, std::vector<std::string>{"ok"});
        EXPECT_EQ(server.dropped_reads(), 1u);
        EXPECT_EQ(server.bytes_read(), 2u) << "a dropped datagram was counted as read -- (size_t)-3 octets";
    }
    qb::io::async::listener::current.clear();
}

// A run of datagrams the server drops does not hold its answers back: a dispatch whose read dropped one is served, and
// its write half runs. Red before: the server ended at the first; and a dispatch that, having dropped its
// datagram, returns before writing leaves the answer waiting for the run to end.
TEST(UdpDatagramOwnErrors, AServerAnswersWhileItDropsARunOfDatagrams) {
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.set_max_read_buffer_size(64);
        server.start();
        const qb::io::endpoint to = qb::io::endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());

        qb::io::udp::socket flood;
        ASSERT_NO_FATAL_FAILURE(open_sender(flood, AF_INET));
        const auto too_long = pattern(200);
        for (int i = 0; i < 50; ++i)
            ASSERT_EQ(flood.write(too_long.data(), too_long.size(), to), 200);
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        // The run is queued at the server before its answer is: the verdict watches the server's own write queue, never
        // when the loopback delivers the answer (the peer's readiness raced the run on macOS and Windows).
        ASSERT_GT(qb::io::socket::handle_read_ready(server.transport().native_handle(), std::chrono::seconds(1)), 0)
            << "the run never reached the server";
        ASSERT_NE(server.publish_to(loopback_of(peer), "late", 4), nullptr);
        server.ready_to_write();

        const auto deadline = steady::now() + 5s;
        while (server.pendingWrite() != 0u && server.dropped_reads() < 50u && server.disconnected_events == 0 && steady::now() < deadline)
            qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
        EXPECT_EQ(server.pendingWrite(), 0u) << "the answer never left";
        EXPECT_LT(server.dropped_reads(), 50u) << "the answer waited for the whole run of datagrams the server dropped";
        EXPECT_EQ(read_within(peer, 1000ms), 4);
        EXPECT_GE(server.dropped_reads(), 1u) << "the server read none of the run: the case proves nothing";
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();
}

// An IPv6 datagram of the largest UDP payload is handed over whole. Red before: Linux and macOS handed 65507 octets of
// it; Windows ended the server (WSAEMSGSIZE).
TEST(UdpDatagramOwnErrors, AServerHandsOverAnIpv6DatagramOfTheLargestUdpPayloadWhole) {
    if (!ipv6_loopback_available())
        GTEST_SKIP() << "IPv6 loopback (::1) is not available on this host";
    qb::io::async::init();
    {
        Server server;
        ASSERT_TRUE(server.transport().init(AF_INET6));
        ASSERT_EQ(server.transport().bind_v6(0, "::1"), 0);
        ASSERT_EQ(server.transport().set_buffer_size(1u << 20), 0);
        server.start();
        const qb::io::endpoint to = qb::io::endpoint().as_in("::1", server.transport().local_endpoint().port());

        qb::io::udp::socket peer;
        ASSERT_NO_FATAL_FAILURE(open_sender(peer, AF_INET6));
        const auto largest = pattern(qb::io::udp::socket::MaxReceivedDatagramSize);
        if (peer.write(largest.data(), largest.size(), to) != static_cast<int>(largest.size()))
            GTEST_SKIP() << "this host sends no 65527-octet IPv6 datagram (error " << qb::io::socket::get_last_errno() << ")";
        ASSERT_EQ(peer.write("ok", 2, to), 2);

        EXPECT_TRUE(pump_until([&] { return server.received.size() >= 2u || server.disconnected_events > 0; }));
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
        ASSERT_EQ(server.received.size(), 2u);
        EXPECT_EQ(server.received[0].size(), largest.size());
        EXPECT_TRUE(server.received[0] == largest) << "the datagram was not handed over whole";
        EXPECT_EQ(server.received[1], "ok");
    }
    qb::io::async::listener::current.clear();
}

// Sends their destinations refuse drop each datagram, counted, and the next one leaves: another family than the socket's
// (EAFNOSUPPORT on Linux, EHOSTUNREACH on macOS; WSAEAFNOSUPPORT or WSAEFAULT on Windows), a port 0 (EINVAL on Linux --
// a port a spoofed sender's datagram makes the reply target; macOS and Winsock send it), a broadcast the socket may not
// send (EACCES on Linux, and on macOS through an interface that broadcasts), a destination never set (EDESTADDRREQ on
// Linux and macOS). Red before: the server ended at the first, and the last never left.
TEST(UdpDatagramOwnErrors, AServerGoesOnAfterSendsTheirDestinationsRefuse) {
    a_server_goes_on_after_sends_their_destinations_refuse(false);
}

// The same for a server bound to every address -- what `bind_v4(port)` binds by default, and where a system may answer
// otherwise: macOS chooses such a socket's source before it sends, and refuses another family (EINVAL) and a port 0
// (EADDRNOTAVAIL) there (measured, as the loopback binding's). Linux and Windows are asserted as for the loopback binding.
TEST(UdpDatagramOwnErrors, AServerBoundToEveryAddressGoesOnAfterSendsTheirDestinationsRefuse) {
    a_server_goes_on_after_sends_their_destinations_refuse(true);
}

// A read-only datagram object (`async::input` on `transport::udp`) goes on after a datagram longer than its cap. Red
// before: it ended at the first.
TEST(UdpDatagramOwnErrors, AnInputOnlyDatagramObjectGoesOnAfterADatagramLongerThanItsCap) {
    qb::io::async::init();
    {
        InputOnly reader;
        ASSERT_EQ(reader.transport().bind_v4(0, "127.0.0.1"), 0);
        reader.set_max_read_buffer_size(64);
        reader.start();
        const qb::io::endpoint to = qb::io::endpoint().as_in("127.0.0.1", reader.transport().local_endpoint().port());

        qb::io::udp::socket peer;
        ASSERT_NO_FATAL_FAILURE(open_sender(peer, AF_INET));
        const auto too_long = pattern(200);
        ASSERT_EQ(peer.write(too_long.data(), too_long.size(), to), 200);
        ASSERT_EQ(peer.write("ok", 2, to), 2);

        EXPECT_TRUE(pump_until([&] { return !reader.received.empty() || reader.disconnected_events > 0; }));
        EXPECT_EQ(reader.disconnected_events, 0u) << "the reader ended on one datagram";
        EXPECT_EQ(reader.received, std::vector<std::string>{"ok"});
        EXPECT_EQ(reader.bytes_read(), 2u) << "a dropped datagram was counted as read -- (size_t)-3 octets";
    }
    qb::io::async::listener::current.clear();
}

// A write-only datagram object (`async::output` on `transport::udp`) goes on after a send its destination refuses. Red
// before: it ended at the first, and the second never left.
TEST(UdpDatagramOwnErrors, AnOutputOnlyDatagramObjectGoesOnAfterASendItsDestinationRefuses) {
    qb::io::async::init();
    {
        qb::io::transport::udp client;
        ASSERT_NO_FATAL_FAILURE(open_receiver(client));

        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        ASSERT_NE(writer.publish_to(qb::io::endpoint().as_in("::1", 9), "refused", 7), nullptr);
        ASSERT_NE(writer.publish_to(loopback_of(client), "left", 4), nullptr);
        writer.start();

        EXPECT_TRUE(pump_until([&] { return writer.pendingWrite() == 0u || writer.disconnected_events > 0; }));
        EXPECT_EQ(writer.disconnected_events, 0u) << "the writer ended on one refused send";
        EXPECT_EQ(writer.dropped_writes(), 1u);
        EXPECT_EQ(read_within(client, 1000ms), 4) << "the datagram after the refused one never left";
    }
    qb::io::async::listener::current.clear();
}

// A write-only datagram object writes ON too, whatever its destinations' family -- one rule for the two async
// bases, the one a head named to an AF_UNIX destination had: three datagrams queued to an IP destination leave in
// one pass (they left one a pass, an iteration of the loop each; held by a mutant: a pass that writes one datagram).
TEST(UdpDatagramOwnErrors, AWriteOnlyDatagramObjectWritesOnWhateverTheFamily) {
    qb::io::async::init();
    {
        qb::io::transport::udp client;
        ASSERT_NO_FATAL_FAILURE(open_receiver(client));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        for (char const *word : {"one", "two", "six"})
            ASSERT_NE(writer.publish_to(loopback_of(client), word, 3), nullptr);
        writer.start();
        for (int pass = 0; pass < 100 && writer.writes == 0u; ++pass)
            qb::io::async::run(EVRUN_NOWAIT);
        EXPECT_EQ(writer.writes, 3u) << "the first pass did not write every datagram queued to an IP destination";
        EXPECT_EQ(writer.pendingWrite(), 0u);
        for (char const *word : {"one", "two", "six"})
            EXPECT_EQ(datagram_within(client, 1000ms), word);
        EXPECT_EQ(writer.disconnected_events, 0u);
    }
    qb::io::async::listener::current.clear();
}

#ifdef _WIN32
// The ICMP report of a server's own answer to a closed port, on a socket that reports it, is dropped as the earlier
// datagram's, and the server reads on. Red before: its read failed with WSAECONNRESET, and the server ended.
TEST(UdpDatagramOwnErrors, AServerGoesOnAfterAnIcmpReportOfItsOwnAnswer) {
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        ASSERT_NO_FATAL_FAILURE(report_port_unreachable(server.transport().native_handle()));
        server.start();
        const auto closed = closed_port_v4();
        ASSERT_NE(closed, 0);
        ASSERT_NE(server.publish_to(qb::io::endpoint().as_in("127.0.0.1", closed), "lost", 4), nullptr);
        server.ready_to_write();
        if (!pump_until([&] { return server.dropped_reads() > 0u || server.disconnected_events > 0; }, 2000ms))
            GTEST_SKIP() << "Windows reported no port unreachable: the case proves nothing here";

        qb::io::udp::socket peer;
        ASSERT_NO_FATAL_FAILURE(open_sender(peer, AF_INET));
        ASSERT_EQ(peer.write("ok", 2, qb::io::endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port())), 2);
        EXPECT_TRUE(pump_until([&] { return !server.received.empty() || server.disconnected_events > 0; }));
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended on the report of its own answer";
        EXPECT_EQ(server.received, std::vector<std::string>{"ok"});
    }
    qb::io::async::listener::current.clear();
}
#endif

#if defined(__linux__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// An AF_UNIX server's answers its peers refuse -- an unnamed sender's (ENOTCONN: Linux reports an unbound sender with
// no address), the empty one of a reply target never set (ENOTCONN), a path gone (ENOENT), a path through a file
// (ENOTDIR), a symlink loop (ELOOP), a socket closed (ECONNREFUSED), a stream listener's (EPROTOTYPE), a datagram past
// the socket's buffer (EMSGSIZE) -- each drop one datagram, counted, and the server answers the next. Red before: the
// first refusal ended the server.
TEST(UdpDatagramOwnErrors, AnAfUnixServerGoesOnAfterAnswersItsPeersRefuse) {
    unix_path server_path{"srv"}, gone{"gone"}, file{"file"}, loop_a{"loop-a"}, loop_b{"loop-b"}, closed{"closed"}, stream{"stream"},
        named{"named"};
    {
        std::ofstream{file.path} << "x";
    }
    std::filesystem::create_symlink(loop_b.path, loop_a.path);
    std::filesystem::create_symlink(loop_a.path, loop_b.path);
    {
        qb::io::udp::socket s;
        ASSERT_EQ(s.bind_un(closed.path), 0); // its path stays, no socket behind it
    }
    const int listener = ::socket(AF_UNIX, SOCK_STREAM, 0);
    ASSERT_GE(listener, 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::strncpy(address.sun_path, stream.path.c_str(), sizeof(address.sun_path) - 1);
    ASSERT_EQ(::bind(listener, reinterpret_cast<sockaddr *>(&address), sizeof(address)), 0);
    ASSERT_EQ(::listen(listener, 1), 0);

    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        server.start();
        std::size_t refused = 0;
        const auto  check   = [&](char const *what) {
            ++refused;
            EXPECT_TRUE(pump_until([&] { return server.dropped_writes() >= refused || server.disconnected_events > 0; }, 2000ms))
                << what << ": the answer was neither refused nor sent";
            EXPECT_EQ(server.disconnected_events, 0u) << what << ": the server ended, reason " << server.disconnect_reason;
            EXPECT_EQ(server.dropped_writes(), refused) << what;
        };

        {
            qb::io::udp::socket unnamed;
            ASSERT_TRUE(unnamed.init(AF_UNIX));
            ASSERT_EQ(unnamed.write("reply", 5, server_path.endpoint()), 5);
            ASSERT_TRUE(pump_until([&] { return !server.received.empty() || server.disconnected_events > 0; }));
            check("an unnamed sender");
        }
        const auto refuse = [&](qb::io::endpoint const &to, std::size_t size, char const *what) {
            ASSERT_NE(server.publish_to(to, std::string(size, 'r').data(), size), nullptr) << what;
            server.ready_to_write();
            check(what);
        };
        refuse(qb::io::endpoint{}, 1, "a reply target never set");
        refuse(gone.endpoint(), 1, "a path gone");
        refuse(qb::io::endpoint().as_un((file.path + "/x").c_str()), 1, "a path through a file");
        refuse(loop_a.endpoint(), 1, "a symlink loop");
        refuse(closed.endpoint(), 1, "a socket closed");
        refuse(stream.endpoint(), 1, "a stream listener");

        qb::io::udp::socket peer;
        ASSERT_EQ(peer.bind_un(named.path), 0);
        ASSERT_EQ(server.transport().set_buffer_size(4096), 0); // an AF_UNIX datagram fits the sender's buffer, or EMSGSIZE
        refuse(named.endpoint(), 16384, "a datagram past the socket's buffer");
        ASSERT_EQ(server.transport().set_buffer_size(1u << 20), 0);

        // The next peer that asks is answered.
        ASSERT_EQ(peer.write("reply", 5, server_path.endpoint()), 5);
        char             buffer[16] = {};
        qb::io::endpoint from;
        int              got = 0;
        EXPECT_TRUE(pump_until([&] {
            if (qb::io::socket::handle_read_ready(peer.native_handle(), 1ms) > 0)
                got = peer.read(buffer, sizeof(buffer), from);
            return got != 0 || server.disconnected_events > 0;
        }));
        EXPECT_EQ(got, 4) << "the server did not answer the next peer";
        EXPECT_EQ(std::string_view(buffer, 4), "pong");
        EXPECT_EQ(server.dropped_writes(), 8u);
        EXPECT_EQ(server.disconnected_events, 0u);
    }
    ::close(listener);
    qb::io::async::listener::current.clear();
}

// An AF_UNIX peer that does not read. Linux refuses a datagram to a destination whose queue is full with a would-block,
// and the sender stays writable -- its own buffer has room --: the answer was retried at once, for ever, and every
// answer queued behind it waited. That refusal concerns its destination alone: the answer is dropped, counted, and the
// next peer is answered. The peer's queue is filled here by other sockets, a few datagrams each -- few enough that a
// refusal is the destination's queue, never the filler's own buffer --, until one is refused: whatever the host's
// net.unix.max_dgram_qlen, every answer to that peer is then refused, and none sits charged to the server's own buffer.
// Red before: the answer to the next peer never left (a mutant holds it too).
TEST(UdpDatagramOwnErrors, AnAfUnixServerDropsItsAnswersToAPeerThatDoesNotRead) {
    constexpr std::size_t kMostQueued = 4098; // past it the host's queue is one this case does not fill
    constexpr std::size_t kAsked      = 16;
    unix_path             server_path{"deaf-srv"}, deaf_path{"deaf"}, next_path{"deaf-next"};
    qb::io::udp::socket   deaf, next;
    ASSERT_EQ(deaf.bind_un(deaf_path.path), 0);
    ASSERT_EQ(next.bind_un(next_path.path), 0);

    const qb::io::endpoint deaf_at = deaf_path.endpoint();
    descriptors            fillers;
    bool                   full = false;
    ASSERT_NO_FATAL_FAILURE(fill_queue_of(deaf_at, fillers, full, kMostQueued));
    if (!full)
        GTEST_SKIP() << "this host queues more than " << kMostQueued << " datagrams at an AF_UNIX socket (net.unix.max_dgram_qlen)";

    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        server.start();
        const qb::io::endpoint to = server_path.endpoint();
        for (std::size_t i = 0; i < kAsked; ++i) {
            ASSERT_EQ(deaf.write("reply", 5, to), 5);
            ASSERT_TRUE(pump_until([&] { return server.received.size() > i || server.disconnected_events > 0; }));
        }
        ASSERT_EQ(next.write("reply", 5, to), 5);

        char             buffer[16] = {};
        qb::io::endpoint from;
        int              got = 0;
        EXPECT_TRUE(pump_until(
            [&] {
                if (qb::io::socket::handle_read_ready(next.native_handle(), 1ms) > 0)
                    got = next.read(buffer, sizeof(buffer), from);
                return got != 0 || server.disconnected_events > 0;
            },
            2000ms))
            << "the answer to the next peer never left: it waited behind the answers to the peer that does not read";
        EXPECT_EQ(got, 4);
        EXPECT_EQ(std::string_view(buffer, 4), "pong");
        EXPECT_EQ(server.dropped_writes(), kAsked) << "an answer to a peer that does not read is dropped, each one";
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
        EXPECT_LE(server.writes, 3 * kAsked) << "the server's writes spun on the peer that does not read";

        // One more, written alone: dropped, and the send's own error left.
        ASSERT_NE(server.publish_to(deaf_at, "late", 4), nullptr);
        EXPECT_EQ(server.write(), qb::io::ErrDatagramDropped);
        EXPECT_TRUE(qb::io::socket::get_last_errno() == EAGAIN || qb::io::socket::get_last_errno() == EWOULDBLOCK)
            << "the send's error was not left as the send's: errno " << qb::io::socket::get_last_errno();
    }
    qb::io::async::listener::current.clear();
}

// An AF_UNIX server reported unwritable -- what its peers have not read charged past a quarter of its send buffer, its
// sends still succeeding -- still drops its answers to a peer whose queue is full, and answers the next peer. Linux
// answers a full destination with a would-block as it answers the socket's own buffer full: told apart by writability,
// those answers were kept for a writability that never came, and the next peer was never answered (red
// before QB-1284).
TEST(UdpDatagramOwnErrors, AnAfUnixServerReportedUnwritableStillDropsTheAnswersAFullPeerRefuses) {
    constexpr std::size_t kAsked = 16;
    unix_path             server_path{"band-srv"}, deaf_path{"band-deaf"}, next_path{"band-next"};
    qb::io::udp::socket   deaf, next;
    ASSERT_EQ(deaf.bind_un(deaf_path.path), 0);
    ASSERT_EQ(next.bind_un(next_path.path), 0);
    descriptors fillers;
    bool        full = false;
    ASSERT_NO_FATAL_FAILURE(fill_queue_of(deaf_path.endpoint(), fillers, full));
    if (!full)
        GTEST_SKIP() << "this host queues more datagrams at an AF_UNIX socket than this case fills (net.unix.max_dgram_qlen)";
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        ASSERT_EQ(server.transport().set_buffer_size(65536), 0); // a quarter a few 4 KiB answers pass
        server.start();
        const qb::io::endpoint to = server_path.endpoint();
        holders                held{"band-hold"};
        ASSERT_NO_FATAL_FAILURE(held.charge(server, to));
        const int fd = server.transport().native_handle();
        ASSERT_FALSE(reported_writable(fd)) << "the server's socket never read unwritable: the case proves nothing";
        ASSERT_LT(charged_to(fd), send_buffer_of(fd)) << "its own buffer is full: not the band where the defect was";
        const std::size_t dropped = server.dropped_writes();

        for (std::size_t i = 0; i < kAsked; ++i) {
            const std::size_t asked = server.received.size();
            ASSERT_EQ(deaf.write("reply", 5, to), 5);
            ASSERT_TRUE(pump_until([&] { return server.received.size() > asked || server.disconnected_events > 0; }));
        }
        ASSERT_EQ(next.write("reply", 5, to), 5);
        std::vector<std::string> got;
        EXPECT_TRUE(pump_until(
            [&] {
                auto now = drain(next);
                got.insert(got.end(), now.begin(), now.end());
                return !got.empty() || server.disconnected_events > 0;
            },
            2000ms))
            << "the answer to the next peer never left: it waited behind the answers to the peer that does not read";
        EXPECT_EQ(got, std::vector<std::string>{"pong"});
        EXPECT_EQ(server.dropped_writes() - dropped, kAsked) << "an answer the full peer refused was not dropped, each one";
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();
}

// In the same band, an answer that is not the first of its pass leaves in it: a handler that publishes three to a peer
// that reads -- one request -- has the three delivered. One datagram a pass, the others waited for a writability that
// never came (red before QB-1284; a mutant holds it too).
TEST(UdpDatagramOwnErrors, AnAfUnixServerReportedUnwritableWritesOnInTheSamePass) {
    unix_path           server_path{"on-srv"}, next_path{"on-next"};
    qb::io::udp::socket next;
    ASSERT_EQ(next.bind_un(next_path.path), 0);
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        ASSERT_EQ(server.transport().set_buffer_size(65536), 0);
        server.start();
        const qb::io::endpoint to = server_path.endpoint();
        holders                held{"on-hold"};
        ASSERT_NO_FATAL_FAILURE(held.charge(server, to));
        const int fd = server.transport().native_handle();
        ASSERT_FALSE(reported_writable(fd)) << "the server's socket never read unwritable: the case proves nothing";
        ASSERT_LT(charged_to(fd), send_buffer_of(fd)) << "its own buffer is full: not the band where the defect was";

        ASSERT_EQ(next.write("three", 5, to), 5);
        std::vector<std::string> got;
        EXPECT_TRUE(pump_until(
            [&] {
                auto now = drain(next);
                got.insert(got.end(), now.begin(), now.end());
                return got.size() >= 3u || server.disconnected_events > 0;
            },
            2000ms))
            << "only " << got.size() << " of the three answers left: the others waited for a writability that never came";
        EXPECT_EQ(got, (std::vector<std::string>{"one", "two", "six"}));
        EXPECT_EQ(server.dropped_writes(), 0u);
    }
    qb::io::async::listener::current.clear();
}

// The write-only twin: an `async::output` object whose burst charges its socket past a quarter of its buffer -- eight
// 4 KiB datagrams to a socket that does not read -- then three to one that does: the three are delivered. One datagram
// a writability event, it stopped where the socket read unwritable (red before QB-1284;
// a mutant holds it too).
TEST(UdpDatagramOwnErrors, AnOutputOnlyAfUnixObjectWritesOnPastAQuarterOfItsBuffer) {
    if (const long qlen = unix_dgram_qlen(); qlen >= 0 && qlen < 7)
        GTEST_SKIP() << "this host queues " << qlen + 1 << " datagrams at an AF_UNIX socket, and the case holds eight at one";
    unix_path           holder_path{"out-holder"}, reader_path{"out-reader"};
    qb::io::udp::socket holder, reader;
    ASSERT_EQ(holder.bind_un(holder_path.path), 0);
    ASSERT_EQ(reader.bind_un(reader_path.path), 0);
    qb::io::async::init();
    {
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init(AF_UNIX));
        ASSERT_EQ(writer.transport().set_buffer_size(65536), 0);
        const std::string big(4096, 'b');
        for (int i = 0; i < 8; ++i)
            ASSERT_NE(writer.publish_to(holder_path.endpoint(), big.data(), big.size()), nullptr);
        for (char const *word : {"one", "two", "six"})
            ASSERT_NE(writer.publish_to(reader_path.endpoint(), word, 3), nullptr);
        writer.start();
        std::vector<std::string> got;
        EXPECT_TRUE(pump_until(
            [&] {
                auto now = drain(reader);
                got.insert(got.end(), now.begin(), now.end());
                return got.size() >= 3u || writer.disconnected_events > 0;
            },
            2000ms))
            << "only " << got.size() << " of the three datagrams left: the burst stopped where the socket read unwritable";
        EXPECT_EQ(got, (std::vector<std::string>{"one", "two", "six"}));
        const int fd = writer.transport().native_handle();
        EXPECT_FALSE(reported_writable(fd)) << "the writer's socket never read unwritable: the case proves nothing";
        EXPECT_LT(charged_to(fd), send_buffer_of(fd));
        EXPECT_EQ(writer.dropped_writes(), 0u);
        EXPECT_EQ(writer.disconnected_events, 0u);
    }
    qb::io::async::listener::current.clear();
}

// A datagram object made from a socket connected to an AF_UNIX peer waits for that peer when its queue is full, and is
// woken as it reads: Linux wakes a connected sender's writability for its peer's reads. Never dropped (told apart
// by a writability test, it was dropped whenever the peer read one between the send and the test). The peer
// named by its path; no destination, which sends to it; and a peer bound to an ABSTRACT name, the object
// bound to a path, the datagram named as recvfrom() reported its sender -- an answer: an abstract name was taken for no
// name, that peer was not the object's, and the answer was dropped. And the peer named
// by its path under another length than the one it was bound with -- the whole of a sockaddr_un, or SUN_LEN() with no
// NUL counted: one name for the system, which sends each to that peer; compared as addresses they were not the
// peer's, its full queue was a third socket's, and the datagram was dropped where it is waited for (`write()`
// answered -3). The object waits while its peer is full -- 200 ms of loop passes --, and the datagram leaves once
// the peer has read. With no destination it makes a write or two in those 200 ms, the pass its start() asked for
// among them, and is woken by the kernel's relay alone (when the peer read before the first pass, nothing ran while it
// was full); named, it is also tried again later, at a bounded rate -- nine writes in 200 ms, the pass of start()
// and the tries 1, 2, 4 ... 50 ms apart (`AnAfUnixObjectTriesItsFullConnectedPeerAgainAtABoundedRate`). Under
// io_uring one write more follows each refused try, at the loop's next iteration: the send the full peer refuses frees
// its buffer, and Linux wakes the socket's writability for it (unix_write_space(): the socket's own buffer has room);
// io_uring's one-shot poll reports that wake as it comes, where epoll asks the socket again and reports nothing
// (unix_dgram_poll(): the peer is full) -- read in the kernel and in qb/src/qb/ev/ev_iouring.c, and measured by a probe
// on the six Linux rows of the lane: one writability reported after each refused send, poll(POLLOUT) 0 at the report,
// none after a send made from it; nine writes under epoll, sixteen under io_uring -- the pass, the 1 ms try with the
// report of the pass's refusal (one event, fed to a watcher already pending), then seven tries and seven reports, each
// one iteration after its try: 1 + 1 + 7 x 2. The bound is twice epoll's, on every backend: a spin makes ten times as many.
// Held by the mutants of the peer's wait, of the abstract name, of a kept datagram's pass and of the path's
// length.
TEST(UdpDatagramOwnErrors, AnAfUnixObjectConnectedToItsPeerWaitsForItAndIsWokenAsItReads) {
    enum class shape { named, no_destination, abstract_as_reported, named_whole_sockaddr, named_sun_len };
    // Each shape in a call of its own: a fatal failure ends that shape, and the shapes after it are still run -- a red
    // names EVERY shape that fails, each under its trace, where it named the first alone.
    const auto waits_for_its_peer = [](const shape how) {
        SCOPED_TRACE(how == shape::named                  ? "the destination named"
                     : how == shape::no_destination       ? "no destination"
                     : how == shape::abstract_as_reported ? "an abstract peer, named as recvfrom() reports it"
                     : how == shape::named_whole_sockaddr ? "the destination named with the whole of a sockaddr_un"
                                                          : "the destination named with SUN_LEN(), no NUL counted");
        unix_path              peer_path{how == shape::no_destination ? "conn-peer-empty" : "conn-peer"}, own_path{"conn-own"};
        const qb::io::endpoint peer_at = how == shape::abstract_as_reported ? abstract_address("conn-peer") : peer_path.endpoint();
        qb::io::udp::socket    peer;
        ASSERT_EQ(peer.bind(peer_at), 0) << "errno " << errno;
        qb::io::socket generic;
        ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
        if (how == shape::abstract_as_reported) {
            // The object bound to a path -- its own name is one --, and asked by its peer before that peer is filled.
            ASSERT_EQ(generic.bind(own_path.endpoint()), 0) << "errno " << errno;
            ASSERT_EQ(generic.connect(peer_at), 0) << "errno " << errno;
            ASSERT_EQ(peer.write("ask", 3, own_path.endpoint()), 3) << "errno " << errno;
        } else
            ASSERT_EQ(generic.connect(peer_at), 0) << "errno " << errno;
        descriptors fillers;
        bool        full = false;
        ASSERT_NO_FATAL_FAILURE(fill_queue_of(peer_at, fillers, full));
        if (!full)
            GTEST_SKIP() << "this host queues more datagrams at an AF_UNIX socket than this case fills (net.unix.max_dgram_qlen)";
        qb::io::async::init();
        const clears_the_listener when_the_shape_ends; // on a fatal failure too: the next shape has a clean loop
        {
            OutputOnly              writer;
            qb::io::transport::udp &datagrams = writer; // its queue: publish() without a destination, the connected peer
            writer.transport()                = qb::io::udp::socket(std::move(generic));
            // non-blocking, as start() makes it: a blocking send to a connected peer whose queue is full waits for it
            ASSERT_EQ(writer.transport().set_nonblocking(true), 0);
            if (how == shape::named)
                ASSERT_NE(writer.publish_to(peer_path.endpoint(), "held", 4), nullptr); // named to its own peer
            else if (how == shape::named_whole_sockaddr || how == shape::named_sun_len) {
                const qb::io::endpoint named =
                    unix_address(peer_path.path, how == shape::named_whole_sockaddr ? path_length::whole_sockaddr : path_length::sun_len);
                ASSERT_NE(named.len(), peer_at.len()) << "the same length as the peer was bound with: the shape proves nothing";
                ASSERT_NE(writer.publish_to(named, "held", 4), nullptr); // its own peer, under another length
            } else if (how == shape::no_destination)
                ASSERT_NE(datagrams.publish("held", 4), nullptr); // no destination: its own peer
            else {
                ASSERT_EQ(read_within(datagrams), 3) << "the object never read what its peer asked";
                ASSERT_EQ(datagrams.getSource().af(), AF_UNIX);
                ASSERT_EQ(datagrams.getSource().len(), peer_at.len()) << "recvfrom() did not report the abstract name whole";
                ASSERT_EQ(datagrams.getSource().un_.sun_path[0], '\0') << "the sender's name is not an abstract one";
                ASSERT_NE(datagrams.publish("held", 4), nullptr); // the answer: named as recvfrom() reported its sender
            }
            const int ret   = writer.write();
            const int error = qb::io::socket::get_last_errno();
            EXPECT_EQ(ret, -1) << "the peer's full queue did not refuse it, or the datagram was dropped";
            EXPECT_TRUE(error == EAGAIN || error == EWOULDBLOCK) << "errno " << error;
            EXPECT_EQ(writer.dropped_writes(), 0u) << "a datagram to the object's own peer was dropped";
            ASSERT_GT(writer.pendingWrite(), 0u);
            writer.start();
            // While its peer is full the object waits: the loop runs, and makes no write to speak of -- the pass of
            // its start(), and for a destination named the later tries of the kept datagram, eight in 200 ms (and
            // under io_uring the one write more each refused try is reported for: above).
            const std::size_t writes = writer.writes;
            const auto        until  = steady::now() + 200ms;
            while (steady::now() < until) {
                qb::io::async::run(EVRUN_NOWAIT);
                std::this_thread::sleep_for(1ms);
            }
            EXPECT_LE(writer.writes - writes, how == shape::no_destination ? 2u : 20u) << "the writer spun on its peer's full queue";
            EXPECT_GT(writer.pendingWrite(), 0u) << "the datagram left, or was dropped, while the peer was full";
            EXPECT_EQ(writer.dropped_writes(), 0u);
            char             octet = 0;
            qb::io::endpoint from;
            ASSERT_EQ(peer.read(&octet, 1, from), 1) << "the peer read none of what filled its queue";
            EXPECT_TRUE(pump_until([&] { return writer.pendingWrite() == 0u || writer.disconnected_events > 0; }, 2000ms))
                << "the writer was not woken as its peer read";
            const auto got = drain(peer);
            ASSERT_FALSE(got.empty());
            EXPECT_EQ(got.back(), "held") << "the datagram to the object's own peer never arrived";
            EXPECT_EQ(writer.dropped_writes(), 0u);
            EXPECT_EQ(writer.disconnected_events, 0u);
        }
    };
    for (const shape how :
         {shape::named, shape::no_destination, shape::abstract_as_reported, shape::named_whole_sockaddr, shape::named_sun_len}) {
        waits_for_its_peer(how);
        if (IsSkipped())
            return; // what this host queues at an AF_UNIX socket is the same for every shape
    }
}

// A datagram named to a THIRD socket whose queue is full, by an object connected to a peer that is full too: dropped at
// that refusal, never waited for as the peer's is. Both are abstract names here, and the object is bound to nothing:
// where an abstract name is no name, a destination with none names the peer of a socket that has none itself, and the
// third socket's datagram is kept for a wake its queue never gives, ahead of every datagram behind it (held by the
// mutant of the abstract name). The object's own peer, named, is still waited for; and each gets its datagram
// once it has read.
TEST(UdpDatagramOwnErrors, AnAfUnixObjectNeverWaitsForAThirdSocketAsItDoesForItsPeer) {
    const qb::io::endpoint peer_at = abstract_address("third-peer"), third_at = abstract_address("third");
    qb::io::udp::socket    peer, third;
    ASSERT_EQ(peer.bind(peer_at), 0) << "errno " << errno;
    ASSERT_EQ(third.bind(third_at), 0) << "errno " << errno;
    descriptors fillers;
    bool        peer_full = false, third_full = false;
    ASSERT_NO_FATAL_FAILURE(fill_queue_of(peer_at, fillers, peer_full));
    ASSERT_NO_FATAL_FAILURE(fill_queue_of(third_at, fillers, third_full));
    if (!peer_full || !third_full)
        GTEST_SKIP() << "this host queues more datagrams at an AF_UNIX socket than this case fills (net.unix.max_dgram_qlen)";
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(peer_at), 0) << "errno " << errno;
    qb::io::transport::udp object;
    object.transport() = qb::io::udp::socket(std::move(generic));
    ASSERT_EQ(object.transport().set_nonblocking(true), 0);

    ASSERT_NE(object.publish_to(third_at, "third", 5), nullptr);
    int ret   = object.write();
    int error = qb::io::socket::get_last_errno();
    EXPECT_EQ(ret, qb::io::ErrDatagramDropped) << "a datagram to a third socket whose queue is full was kept, error " << error;
    EXPECT_TRUE(error == EAGAIN || error == EWOULDBLOCK) << "errno " << error;
    EXPECT_EQ(object.dropped_writes(), 1u);
    ASSERT_EQ(object.pendingWrite(), 0u) << "the datagram to the third socket stayed at the head of the queue";

    ASSERT_NE(object.publish_to(peer_at, "held", 4), nullptr); // its own peer, named: waited for
    ret   = object.write();
    error = qb::io::socket::get_last_errno();
    EXPECT_EQ(ret, -1) << "the peer's full queue did not refuse it, or the datagram was dropped";
    EXPECT_TRUE(error == EAGAIN || error == EWOULDBLOCK) << "errno " << error;
    EXPECT_EQ(object.dropped_writes(), 1u) << "a datagram to the object's own peer was dropped";

    char             octet = 0;
    qb::io::endpoint from;
    ASSERT_EQ(peer.read(&octet, 1, from), 1) << "the peer read none of what filled its queue";
    EXPECT_EQ(object.write(), 4) << "the datagram kept for the peer did not leave once it had read, error " << qb::io::socket::get_last_errno();
    ASSERT_EQ(third.read(&octet, 1, from), 1) << "the third socket read none of what filled its queue";
    ASSERT_NE(object.publish_to(third_at, "third", 5), nullptr);
    EXPECT_EQ(object.write(), 5) << "a datagram to the third socket did not leave once it had read";
    const auto got = drain(third);
    ASSERT_FALSE(got.empty());
    EXPECT_EQ(got.back(), "third");
    EXPECT_EQ(object.dropped_writes(), 1u);

    // And with paths: a path is the peer's when it is the peer's whole path, octet for octet -- never when it begins
    // it, nor when the peer's begins it (the path is compared as the C string it is; held by a mutant). The
    // two abstract names above are such a pair too, "...-third" and "...-third-peer": a name of either kind that
    // begins the peer's is stopped there (held by a mutant), which is why the paths have a mutant of their own.
    unix_path           middle_path{"third-near"}, shorter_path{"third-ne"}, longer_path{"third-near-by"};
    qb::io::udp::socket middle, shorter, longer;
    ASSERT_EQ(middle.bind_un(middle_path.path), 0) << "errno " << errno;
    ASSERT_EQ(shorter.bind_un(shorter_path.path), 0) << "errno " << errno;
    ASSERT_EQ(longer.bind_un(longer_path.path), 0) << "errno " << errno;
    ASSERT_EQ(middle_path.path.compare(0, shorter_path.path.size(), shorter_path.path), 0);
    ASSERT_EQ(longer_path.path.compare(0, middle_path.path.size(), middle_path.path), 0);
    bool middle_full = false, shorter_full = false, longer_full = false;
    ASSERT_NO_FATAL_FAILURE(fill_queue_of(middle_path.endpoint(), fillers, middle_full));
    ASSERT_NO_FATAL_FAILURE(fill_queue_of(shorter_path.endpoint(), fillers, shorter_full));
    ASSERT_NO_FATAL_FAILURE(fill_queue_of(longer_path.endpoint(), fillers, longer_full));
    ASSERT_TRUE(middle_full && shorter_full && longer_full) << "a queue this host filled above was not filled here";
    qb::io::socket by_path;
    ASSERT_TRUE(by_path.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(by_path.connect(middle_path.endpoint()), 0) << "errno " << errno;
    qb::io::transport::udp neighbour;
    neighbour.transport() = qb::io::udp::socket(std::move(by_path));
    ASSERT_EQ(neighbour.transport().set_nonblocking(true), 0);
    std::size_t dropped = 0;
    for (const unix_path *other : {&shorter_path, &longer_path}) {
        ASSERT_NE(neighbour.publish_to(other->endpoint(), "third", 5), nullptr);
        ret   = neighbour.write();
        error = qb::io::socket::get_last_errno();
        EXPECT_EQ(ret, qb::io::ErrDatagramDropped) << other->path << " was taken for the peer at " << middle_path.path << ", error " << error;
        EXPECT_EQ(neighbour.dropped_writes(), ++dropped) << other->path;
        ASSERT_EQ(neighbour.pendingWrite(), 0u) << "a datagram to a third socket stayed at the head of the queue";
    }
    ASSERT_NE(neighbour.publish_to(middle_path.endpoint(), "held", 4), nullptr); // the peer's own path: waited for
    EXPECT_EQ(neighbour.write(), -1) << "the peer's full queue did not refuse it, or the datagram was dropped";
    EXPECT_EQ(neighbour.dropped_writes(), 2u) << "a datagram to the object's own peer was dropped";
}

// A datagram named to a peer that RESTARTED -- the socket the object is connected to closed, another bound at its path,
// its queue full -- ends the object, never waited for. What
// the object is connected to is a socket, and its name designates another one now: a new socket bound at the path is
// not the peer. The datagram named to the peer goes to that socket itself, unnamed -- the object's socket was adopted
// connected to that name, which `udp::socket` knows --; it answers that it is gone (ECONNREFUSED), and the object ends
// there, told. Sent by its name and kept on that name's refusal, it was waited for on a socket the system reports
// writable: a write at every pass, for ever (two mutants hold it). Dropped on that
// refusal instead, it left the socket sending by name: to the new socket -- a
// restarted server's client, its answers refused (EPERM), never told.
TEST(UdpDatagramOwnErrors, ADatagramNamedToAPeerThatRestartedEndsTheObjectNeverWaitedFor) {
    unix_path              peer_path{"restart-peer"};
    const qb::io::endpoint peer_at = peer_path.endpoint();
    auto                   first   = std::make_unique<qb::io::udp::socket>();
    ASSERT_EQ(first->bind_un(peer_path.path), 0);
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(peer_at), 0) << "errno " << errno;
    first.reset(); // the peer restarts: its socket closed, its path bound again by another
    std::error_code ignored;
    std::filesystem::remove(peer_path.path, ignored);
    qb::io::udp::socket second;
    ASSERT_EQ(second.bind_un(peer_path.path), 0) << "errno " << errno;
    descriptors fillers;
    bool        full = false;
    ASSERT_NO_FATAL_FAILURE(fill_queue_of(peer_at, fillers, full));
    if (!full)
        GTEST_SKIP() << "this host queues more datagrams at an AF_UNIX socket than this case fills (net.unix.max_dgram_qlen)";
    qb::io::async::init();
    {
        OutputOnly writer;
        writer.transport() = qb::io::udp::socket(std::move(generic));
        ASSERT_EQ(writer.transport().set_nonblocking(true), 0);
        // The premise: the system still names the closed socket as the peer, by the path the new one is bound to.
        ASSERT_TRUE(qb::io::transport::udp::identity(writer.transport().peer_endpoint()) == qb::io::transport::udp::identity(peer_at))
            << "the system no longer names the closed socket as the peer: the case's premise moved";

        ASSERT_NE(writer.publish_to(peer_at, "held", 4), nullptr);
        writer.start();
        writer.ready_to_write();
        EXPECT_TRUE(pump_until([&] { return writer.disconnected_events > 0; }, 2000ms))
            << "the writer was never told its peer is gone: writes " << writer.writes << ", dropped " << writer.dropped_writes();
        EXPECT_EQ(writer.disconnected_events, 1u);
        EXPECT_EQ(writer.system_error(), ECONNREFUSED) << "the socket the object was connected to did not answer that it is gone";
        EXPECT_EQ(writer.dropped_writes(), 0u) << "the datagram to the peer gone was dropped: the object told late, or never";
        EXPECT_LE(writer.writes, 2u) << "the writer spun on a queue that is not its peer's";
        const auto got = drain(second);
        EXPECT_TRUE(std::find(got.begin(), got.end(), std::string("held")) == got.end())
            << "the datagram left by name, to the new socket bound at the path";
    }
    qb::io::async::listener::current.clear();
}

// A peer connected to an AF_UNIX server has no queue limit there: the answers it does not read stay charged to the
// server until they fill its send buffer, and every send then waits -- whoever it is for, without spinning, never a
// drop -- until that peer reads; then everything leaves, in order. The server's own buffer, told apart from a full
// destination by what is charged to it (the first case of the kept arm). Held by two mutants: the own buffer taken for
// a destination's, and a pass asked for a datagram kept -- one a pass.
TEST(UdpDatagramOwnErrors, AnAfUnixServerWhoseBufferAConnectedPeerHoldsWaitsWithoutSpinning) {
    unix_path server_path{"own-srv"}, hog_path{"own-hog"}, next_path{"own-next"};
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        ASSERT_EQ(server.transport().set_buffer_size(16384), 0); // a buffer a few 4 KiB answers fill
        server.start();
        const qb::io::endpoint to = server_path.endpoint();
        const int              fd = server.transport().native_handle();

        qb::io::socket generic;
        ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
        ASSERT_EQ(generic.bind(hog_path.endpoint()), 0);
        ASSERT_EQ(generic.connect(to), 0); // connected to the server: no queue limit for what the server sends it
        qb::io::udp::socket hog(std::move(generic));
        for (int i = 0; i < 64 && server.pendingWrite() == 0u; ++i) {
            const std::size_t asked = server.received.size();
            ASSERT_EQ(hog.write("big", 3, qb::io::endpoint{}), 3);
            ASSERT_TRUE(pump_until([&] { return server.received.size() > asked || server.disconnected_events > 0; }));
        }
        ASSERT_GT(server.pendingWrite(), 0u) << "the hog never filled the server's buffer: the case proves nothing";
        ASSERT_GE(charged_to(fd), send_buffer_of(fd)) << "an answer was kept below the whole of the buffer";
        EXPECT_EQ(server.dropped_writes(), 0u) << "an answer the server's own buffer refused was dropped";

        qb::io::udp::socket next;
        ASSERT_EQ(next.bind_un(next_path.path), 0);
        const std::size_t asked = server.received.size();
        ASSERT_EQ(next.write("reply", 5, to), 5);
        ASSERT_TRUE(pump_until([&] { return server.received.size() > asked || server.disconnected_events > 0; }));
        const std::size_t writes = server.writes;
        const auto        until  = steady::now() + 200ms;
        while (steady::now() < until) {
            qb::io::async::run(EVRUN_NOWAIT);
            std::this_thread::sleep_for(1ms);
        }
        EXPECT_LE(server.writes - writes, 2u) << "the server's writes spun on its own full buffer";
        EXPECT_TRUE(drain(next).empty()) << "an answer left while the server's buffer was full";

        const auto held = drain(hog); // the hog reads: everything kept leaves, in order
        EXPECT_FALSE(held.empty());
        std::vector<std::string> got;
        EXPECT_TRUE(pump_until(
            [&] {
                auto now = drain(next);
                got.insert(got.end(), now.begin(), now.end());
                return !got.empty() || server.disconnected_events > 0;
            },
            2000ms))
            << "the kept answers never left once the hog read";
        EXPECT_EQ(got, std::vector<std::string>{"pong"});
        EXPECT_EQ(server.dropped_writes(), 0u);
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();
}

// An answer the server's own buffer refuses is not dropped when a receiver reads a datagram before that refusal is told
// apart. What is charged to the server falls as its peers read: one reading of it, taken after the refused send, read a
// buffer a receiver had just read from as a destination's full queue, and dropped an answer for a peer that reads. Here
// a thread reads one datagram from the hog 500 µs after the request whose answer the buffer refuses; nothing is
// dropped, and every answer arrives. The window is a system call wide: the case is deterministic -- red under that one
// reading of the charge -- with a 2 ms pause planted where the refusal is told apart (a plant no build carries), and
// it holds without one; the case after this one needs no plant.
//
// What this case witnesses and what it does not. As the tree builds it, it cannot go red: a tree with the defect --
// one reading of the charge -- passed it five times of five. It is a witness with the plant alone, which no build
// carries: planted, the case is red on that tree and green on the fix.
TEST(UdpDatagramOwnErrors, AnAnswerItsOwnBufferRefusedIsNotDroppedWhenAReceiverReadsMeanwhile) {
    unix_path server_path{"race-srv"}, hog_path{"race-hog"};
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        ASSERT_EQ(server.transport().set_buffer_size(16384), 0); // a buffer a few 4 KiB answers fill
        server.start();
        const qb::io::endpoint to = server_path.endpoint();
        const int              fd = server.transport().native_handle();

        qb::io::socket generic;
        ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
        ASSERT_EQ(generic.bind(hog_path.endpoint()), 0);
        ASSERT_EQ(generic.connect(to), 0); // connected to the server: no queue limit for what the server sends it
        qb::io::udp::socket hog(std::move(generic));
        std::size_t         asked = 0;
        for (; asked < 64 && charged_to(fd) < send_buffer_of(fd); ++asked) {
            ASSERT_EQ(hog.write("big", 3, qb::io::endpoint{}), 3);
            ASSERT_TRUE(pump_until([&] {
                return (server.received.size() > asked && server.pendingWrite() == 0u) || server.disconnected_events > 0;
            })) << "an answer the server's buffer had room for did not leave";
        }
        ASSERT_GE(charged_to(fd), send_buffer_of(fd)) << "the hog never filled the server's buffer: the case proves nothing";
        ASSERT_EQ(server.dropped_writes(), 0u);

        std::atomic<bool> go{false};
        std::atomic<int>  taken{0};
        std::thread       reader([&go, &taken, hog_fd = hog.native_handle()] {
            while (!go.load())
                std::this_thread::yield();
            std::this_thread::sleep_for(500us);
            char buffer[8192];
            if (::recv(hog_fd, buffer, sizeof(buffer), 0) > 0)
                taken.fetch_add(1);
        });
        const bool        sent = hog.write("big", 3, qb::io::endpoint{}) == 3; // its answer is refused: the server's buffer is full
        go.store(true);
        const bool heard = pump_until([&] { return server.received.size() > asked || server.disconnected_events > 0; });
        reader.join();
        ASSERT_TRUE(sent) << "errno " << errno;
        ASSERT_TRUE(heard) << "the server never heard the request whose answer its buffer refuses";
        EXPECT_EQ(taken.load(), 1) << "the thread read no datagram from the hog";
        EXPECT_EQ(server.dropped_writes(), 0u)
            << "an answer the server's own buffer refused was dropped: a receiver read one datagram before the refusal was told apart";

        // The hog reads on: what was kept leaves, and every answer it asked for arrives.
        std::size_t answers = static_cast<std::size_t>(taken.load());
        EXPECT_TRUE(pump_until(
            [&] {
                answers += drain(hog).size();
                return (server.pendingWrite() == 0u && answers == asked + 1) || server.disconnected_events > 0;
            },
            5000ms))
            << "only " << answers << " of the " << asked + 1 << " answers reached the hog";
        EXPECT_EQ(server.dropped_writes(), 0u);
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();
}

// The same with no plant, at a load: a peer connected to the server reads its answers from a thread, one each time the
// server's buffer is full -- a peer that reads, slower than it is written to --, while it asks for more than 200 000 of
// them, three a request. Every refusal there is the server's own buffer, which that peer empties as the refusal is told
// apart: not one answer is dropped, and each arrives -- a peer connected to the server has no queue to overflow (red
// under one reading of the charge, which dropped an answer whenever the reader got in first; held by a mutant too). A
// witness on a host of two processors or more: the reader's thread must read between a
// refused send and what tells it apart, and on one processor it runs only once the server's thread is descheduled --
// there the case may hold on a tree that drops. Its premise, an answer KEPT at least once, is the tree's as it is
// built: with the 2 ms pause of the case before this one planted, the reader has read by the time a refusal is told
// apart, each refused answer leaves at that second send, and none is kept unless the reader's thread stalls --
// measured on two trees -- one run of five, then two of five: those end on that premise alone, nothing dropped.
TEST(UdpDatagramOwnErrors, AnAfUnixServerLosesNoAnswerToAPeerThatReadsWhileItsBufferFills) {
    constexpr std::size_t kRequests = 70000, kAnswers = 3 * kRequests;
    constexpr std::size_t kBacklog = 65536; // octets queued at the server past which the peer asks for nothing more
    unix_path             server_path{"load-srv"}, hog_path{"load-hog"};
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        ASSERT_EQ(server.transport().set_buffer_size(4096), 0); // a buffer a few answers fill
        server.start();
        const qb::io::endpoint to    = server_path.endpoint();
        const int              fd    = server.transport().native_handle();
        const int              whole = send_buffer_of(fd);
        ASSERT_GT(whole, 0);

        qb::io::socket generic;
        ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
        ASSERT_EQ(generic.bind(hog_path.endpoint()), 0);
        ASSERT_EQ(generic.connect(to), 0); // connected to the server: no queue limit for what the server sends it
        qb::io::udp::socket hog(std::move(generic));

        std::atomic<bool>        stop{false}, flush{false};
        std::atomic<std::size_t> taken{0};
        std::thread              reader([&stop, &flush, &taken, fd, whole, hog_fd = hog.native_handle()] {
            char buffer[64];
            while (!stop.load()) {
                // one datagram each time the server's buffer is full; everything once the asking is over
                if ((flush.load() || charged_to(fd) >= whole) && ::recv(hog_fd, buffer, sizeof(buffer), MSG_DONTWAIT) > 0)
                    taken.fetch_add(1);
                else
                    std::this_thread::yield();
            }
        });
        // One datagram a pass: a request while the server's queue is short, else a word it answers nothing to -- its
        // read still runs the write half that sends what was kept.
        bool        heard     = true;
        std::size_t requested = 0;
        for (std::size_t sent = 0; requested < kRequests && heard; ++sent) {
            const bool ask = server.pendingWrite() < kBacklog;
            heard          = ask ? hog.write("three", 5, qb::io::endpoint{}) == 5 : hog.write("t", 1, qb::io::endpoint{}) == 1;
            for (int pass = 0; heard && server.received.size() <= sent && pass < 100000; ++pass)
                qb::io::async::run(EVRUN_NOWAIT);
            heard = heard && server.received.size() > sent && server.disconnected_events == 0;
            requested += ask ? 1u : 0u;
        }
        const std::size_t dropped_while_asked = server.dropped_writes();
        flush.store(true);
        const auto deadline = steady::now() + 60s;
        while (heard && steady::now() < deadline && server.disconnected_events == 0
               && (server.pendingWrite() != 0u || taken.load() + server.dropped_writes() < kAnswers))
            qb::io::async::run(EVRUN_NOWAIT);
        stop.store(true);
        reader.join();
        ASSERT_TRUE(heard) << "the server stopped hearing its peer after " << requested << " requests, errno " << errno;
        EXPECT_EQ(dropped_while_asked, 0u) << "an answer the server's own buffer refused was dropped while its peer read";
        EXPECT_EQ(server.dropped_writes(), 0u);
        EXPECT_EQ(taken.load(), kAnswers) << "an answer never reached the peer that reads";
        EXPECT_EQ(server.pendingWrite(), 0u);
        EXPECT_GT(server.writes, kAnswers) << "no answer was ever kept, each refusal taken by the next send: the case proves nothing";
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();
}

// In the band where the server's socket reads unwritable, a datagram published OUTSIDE a read dispatch leaves: by
// `publish_to()` and `ready_to_write()`, by the object's own `publish()` (`<<`), and by a `start()` that finds one
// queued. Past a quarter of its buffer charged Linux neither reports the socket writable nor wakes it, and those calls
// only watched for a writability: a datagram queued from a timer, an actor's event or another object's handler waited
// for the server's next read -- for ever in a protocol that pushes (red at each leg; four mutants, the request never
// armed among them).
TEST(UdpDatagramOwnErrors, AnAfUnixServerReportedUnwritableWritesWhatIsPublishedOutsideARead) {
    unix_path           server_path{"push-srv"}, next_path{"push-next"};
    qb::io::udp::socket next;
    ASSERT_EQ(next.bind_un(next_path.path), 0);
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        ASSERT_EQ(server.transport().set_buffer_size(65536), 0);
        server.start();
        const qb::io::endpoint to = server_path.endpoint(), next_at = next_path.endpoint();
        holders                held{"push-hold"};
        ASSERT_NO_FATAL_FAILURE(held.charge(server, to));
        const int fd = server.transport().native_handle();
        ASSERT_FALSE(reported_writable(fd)) << "the server's socket never read unwritable: the case proves nothing";
        ASSERT_LT(charged_to(fd), send_buffer_of(fd)) << "its own buffer is full: not the band where the defect was";
        ASSERT_EQ(server.pendingWrite(), 0u);

        std::vector<std::string> got;
        const auto               arrived = [&](std::size_t count) {
            return pump_until(
                [&] {
                    auto now = drain(next);
                    got.insert(got.end(), now.begin(), now.end());
                    return got.size() >= count || server.disconnected_events > 0;
                },
                2000ms);
        };
        ASSERT_NE(server.publish_to(next_at, "one", 3), nullptr);
        server.ready_to_write();
        EXPECT_TRUE(arrived(1)) << "a datagram published outside a read, then ready_to_write(), never left";
        EXPECT_EQ(got, std::vector<std::string>{"one"});

        server.setDestination(next_at);
        server << std::string_view("two");
        EXPECT_TRUE(arrived(2)) << "a datagram the object's own publish() queued outside a read never left";
        EXPECT_EQ(got, (std::vector<std::string>{"one", "two"}));

        server.stop();
        ASSERT_NE(server.publish_to(next_at, "six", 3), nullptr);
        server.start();
        EXPECT_TRUE(arrived(3)) << "a datagram queued before start() never left";
        EXPECT_EQ(got, (std::vector<std::string>{"one", "two", "six"}));

        // `publish()` with no operand, and the datagram appended to what it returns: its record is made as `publish()`
        // begins the datagram -- a head looked at before that misses it (held by a mutant).
        server.setDestination(next_at);
        static_cast<qb::io::async::io<Server> &>(server).publish() << std::string_view("four");
        EXPECT_TRUE(arrived(4)) << "a datagram appended to what publish() returned, outside a read, never left";
        EXPECT_EQ(got, (std::vector<std::string>{"one", "two", "six", "four"}));

        EXPECT_FALSE(reported_writable(fd)) << "the server's socket read writable again: the legs above proved nothing";
        EXPECT_EQ(server.dropped_writes(), 0u);
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();
}

// A handler that publishes more than one pass writes, in that band: every datagram arrives. A pass writes 64 datagrams
// at most; what it left waited for a writability that never came, or for the server's next read -- 65 of 70 arrived
// (held by a mutant: no pass after a budget). The peer is connected to the server, which lifts its queue's limit.
TEST(UdpDatagramOwnErrors, AnAfUnixServerReportedUnwritableWritesABurstPastOnePass) {
    if (const long qlen = unix_dgram_qlen(); qlen >= 0 && qlen < 7)
        GTEST_SKIP() << "this host queues " << qlen + 1 << " datagrams at an AF_UNIX socket, and the case holds eight at one";
    unix_path server_path{"burst-srv"}, next_path{"burst-next"};
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        ASSERT_EQ(server.transport().set_buffer_size(131072), 0); // a quarter a few 4 KiB answers pass, room for the burst
        server.start();
        const qb::io::endpoint to = server_path.endpoint();
        holders                held{"burst-hold"};
        ASSERT_NO_FATAL_FAILURE(held.charge(server, to));
        const int fd = server.transport().native_handle();
        ASSERT_FALSE(reported_writable(fd)) << "the server's socket never read unwritable: the case proves nothing";
        ASSERT_LT(charged_to(fd), send_buffer_of(fd)) << "its own buffer is full: not the band where the defect was";

        qb::io::socket generic;
        ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
        ASSERT_EQ(generic.bind(next_path.endpoint()), 0);
        ASSERT_EQ(generic.connect(to), 0); // connected to the server: no queue limit for what the server sends it
        qb::io::udp::socket next(std::move(generic));
        ASSERT_EQ(next.write("burst", 5, qb::io::endpoint{}), 5);
        std::vector<std::string> got, expected;
        for (int i = 0; i < kBurst; ++i)
            expected.push_back(burst_word(i));
        EXPECT_TRUE(pump_until(
            [&] {
                auto now = drain(next);
                got.insert(got.end(), now.begin(), now.end());
                return got.size() >= expected.size() || server.disconnected_events > 0;
            },
            2000ms))
            << "only " << got.size() << " of the " << kBurst << " answers left: the rest waited for the server's next read";
        EXPECT_EQ(got, expected);
        EXPECT_EQ(server.dropped_writes(), 0u);
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();
}

// The write-only twin: an `async::output` object whose socket reads unwritable -- eight 4 KiB datagrams written to a
// socket that does not read -- writes what is published after them: by `publish_to()` and `ready_to_write()`, by its
// own `publish()` (`<<`), and by a `start()` that finds a datagram queued. It reads nothing, so nothing ever dispatched
// it again: those datagrams waited for ever (red at each leg; four mutants, one of them for
// the pass that finds its datagram written already).
TEST(UdpDatagramOwnErrors, AnOutputOnlyAfUnixObjectPastAQuarterOfItsBufferWritesWhatIsPublishedLater) {
    if (const long qlen = unix_dgram_qlen(); qlen >= 0 && qlen < 7)
        GTEST_SKIP() << "this host queues " << qlen + 1 << " datagrams at an AF_UNIX socket, and the case holds eight at one";
    unix_path           holder_path{"later-holder"}, reader_path{"later-reader"};
    qb::io::udp::socket holder, reader;
    ASSERT_EQ(holder.bind_un(holder_path.path), 0);
    ASSERT_EQ(reader.bind_un(reader_path.path), 0);
    qb::io::async::init();
    {
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init(AF_UNIX));
        ASSERT_EQ(writer.transport().set_buffer_size(65536), 0);
        const qb::io::endpoint reader_at = reader_path.endpoint();
        const std::string      big(4096, 'b');
        for (int i = 0; i < 8; ++i)
            ASSERT_NE(writer.publish_to(holder_path.endpoint(), big.data(), big.size()), nullptr);
        writer.start();
        ASSERT_TRUE(pump_until([&] { return writer.pendingWrite() == 0u || writer.disconnected_events > 0; }, 2000ms))
            << "the eight datagrams to the socket that does not read never left";
        const int fd = writer.transport().native_handle();
        ASSERT_FALSE(reported_writable(fd)) << "the writer's socket never read unwritable: the case proves nothing";
        ASSERT_LT(charged_to(fd), send_buffer_of(fd)) << "its own buffer is full: not the band where the defect was";
        ASSERT_EQ(writer.dropped_writes(), 0u);

        std::vector<std::string> got;
        const auto               arrived = [&](std::size_t count) {
            return pump_until(
                [&] {
                    auto now = drain(reader);
                    got.insert(got.end(), now.begin(), now.end());
                    return got.size() >= count || writer.disconnected_events > 0;
                },
                2000ms);
        };
        for (char const *word : {"one", "two", "six"})
            ASSERT_NE(writer.publish_to(reader_at, word, 3), nullptr);
        writer.ready_to_write();
        EXPECT_TRUE(arrived(3)) << "only " << got.size() << " of the three datagrams published, then ready_to_write(), left";
        EXPECT_EQ(got, (std::vector<std::string>{"one", "two", "six"}));

        writer.setDestination(reader_at);
        writer << std::string_view("four");
        EXPECT_TRUE(arrived(4)) << "a datagram the object's own publish() queued never left";

        writer.stop();
        ASSERT_NE(writer.publish_to(reader_at, "five", 4), nullptr);
        writer.start();
        EXPECT_TRUE(arrived(5)) << "a datagram queued before start() never left";
        EXPECT_EQ(got, (std::vector<std::string>{"one", "two", "six", "four", "five"}));

        // A pass asked for a datagram that is written before the pass comes writes nothing: it asks the queue again.
        ASSERT_NE(writer.publish_to(reader_at, "last", 4), nullptr);
        writer.ready_to_write();
        const std::size_t writes = writer.writes;
        ASSERT_EQ(writer.write(), 4) << "errno " << errno; // written here, before the loop runs
        for (int pass = 0; pass < 3; ++pass)
            qb::io::async::run(EVRUN_NOWAIT);
        EXPECT_EQ(writer.writes, writes + 1u) << "the pass asked for a datagram written meanwhile wrote on an empty queue";
        EXPECT_TRUE(arrived(6));

        // `publish()` with no operand, and the datagram appended to what it returns (held by a mutant).
        writer.setDestination(reader_at);
        static_cast<qb::io::async::output<OutputOnly> &>(writer).publish() << std::string_view("more");
        EXPECT_TRUE(arrived(7)) << "a datagram appended to what publish() returned never left";
        ASSERT_FALSE(got.empty());
        EXPECT_EQ(got.back(), "more");

        EXPECT_FALSE(reported_writable(fd)) << "the writer's socket read writable again: the legs above proved nothing";
        EXPECT_EQ(writer.dropped_writes(), 0u);
        EXPECT_EQ(writer.disconnected_events, 0u);
    }
    qb::io::async::listener::current.clear();
}

// A burst named to an AF_UNIX destination is written 64 datagrams a pass, never more: between two passes the loop
// serves its other watchers -- here a UDP server is handed a datagram sent after the burst's first pass, long before
// its last. A pass with no bound wrote the whole queue from one event, and everything else on the loop waited for it
// (the budget had no witness; held by a mutant). The burst's reader is connected to the writer, which lifts
// its queue's limit, and is read between the passes.
TEST(UdpDatagramOwnErrors, ABurstNamedToAnAfUnixDestinationLeavesTheLoopBetweenItsPasses) {
    constexpr std::size_t kAPass = 64, kPasses = 8, kDatagrams = kAPass * kPasses;
    unix_path             writer_path{"budget-writer"}, reader_path{"budget-reader"};
    qb::io::async::init();
    {
        Server witness; // another watcher of the same loop
        ASSERT_EQ(witness.transport().bind_v4(0, "127.0.0.1"), 0);
        witness.start();
        qb::io::udp::socket peer;
        ASSERT_NO_FATAL_FAILURE(open_sender(peer, AF_INET));

        OutputOnly writer;
        ASSERT_EQ(writer.transport().bind_un(writer_path.path), 0);
        ASSERT_EQ(writer.transport().set_buffer_size(1u << 20), 0); // room for a pass, whatever the host's default
        qb::io::socket generic;
        ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
        ASSERT_EQ(generic.bind(reader_path.endpoint()), 0);
        ASSERT_EQ(generic.connect(writer_path.endpoint()), 0); // connected to the writer: no queue limit for what it is sent
        qb::io::udp::socket reader(std::move(generic));
        for (std::size_t i = 0; i < kDatagrams; ++i)
            ASSERT_NE(writer.publish_to(reader_path.endpoint(), "f", 1), nullptr);
        writer.start();

        for (int pass = 0; pass < 100 && writer.writes == 0u; ++pass)
            qb::io::async::run(EVRUN_NOWAIT);
        EXPECT_EQ(writer.writes, kAPass) << "the burst's first pass did not stop at its budget";
        ASSERT_GT(writer.pendingWrite(), 0u) << "one pass wrote the whole burst";
        std::size_t read = drain(reader).size();

        ASSERT_EQ(peer.write("ok", 2, qb::io::endpoint().as_in("127.0.0.1", witness.transport().local_endpoint().port())), 2);
        for (int pass = 0; pass < 3 && witness.received.empty(); ++pass) {
            qb::io::async::run(EVRUN_NOWAIT);
            read += drain(reader).size();
        }
        EXPECT_EQ(witness.received, std::vector<std::string>{"ok"}) << "the loop's other watcher was not served between the burst's passes";
        EXPECT_GT(writer.pendingWrite(), 0u) << "the burst was over before the loop served its other watcher";

        std::size_t most = 0;
        for (int pass = 0; pass < 1000 && writer.pendingWrite() != 0u && writer.disconnected_events == 0; ++pass) {
            const std::size_t before = writer.writes;
            qb::io::async::run(EVRUN_NOWAIT);
            most = std::max(most, writer.writes - before);
            read += drain(reader).size();
        }
        EXPECT_EQ(writer.pendingWrite(), 0u) << "the burst never left whole";
        EXPECT_LE(most, kAPass) << "a pass wrote more datagrams than its budget";
        EXPECT_EQ(writer.writes, kDatagrams) << "a datagram was written twice, or refused";
        EXPECT_EQ(read + drain(reader).size(), kDatagrams);
        EXPECT_EQ(writer.dropped_writes(), 0u);
        EXPECT_EQ(writer.disconnected_events, 0u);
    }
    qb::io::async::listener::current.clear();
}

// An answer the server's own buffer refused is tried again once the peers that filled it have read -- however little
// they read. A peer that does not read holds more than a quarter of the server's send buffer, where Linux reports the
// socket unwritable and no longer wakes it; a second peer asks for a burst that fills the rest: about half of it
// leaves, the next answer is refused and kept. That peer then reads everything it was sent: the buffer has room, and
// nothing tells the server -- no writability, no wake, no read, no publication. The answers kept waited there for ever
// (red with no later try: 32 of the 70 arrive). Kept, a head named to an AF_UNIX destination is tried again
// later, at a bounded rate: the rest arrives. And while the buffer is full the server writes nothing: each later try
// reads what is charged to the socket first -- and a publish the transport refuses whole asks for no pass at all.
// Mutants: no later try, a later try that writes into a full buffer, one that never finds room, and a publish that
// queued nothing asks its loop all the same.
TEST(UdpDatagramOwnErrors, AnAfUnixServerTriesAgainWhatItsOwnBufferRefusedOnceItsPeersHaveRead) {
    unix_path server_path{"again-srv"}, next_path{"again-next"};
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        ASSERT_EQ(server.transport().set_buffer_size(16384), 0); // a buffer one 4 KiB answer charges past its quarter
        server.start();
        const qb::io::endpoint to = server_path.endpoint();
        holders                held{"again-hold"};
        ASSERT_NO_FATAL_FAILURE(held.charge(server, to));
        const int fd = server.transport().native_handle();
        ASSERT_FALSE(reported_writable(fd)) << "the server's socket never read unwritable: the case proves nothing";
        ASSERT_LT(charged_to(fd), send_buffer_of(fd)) << "its own buffer is full already: the burst would not begin";

        qb::io::socket generic;
        ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
        ASSERT_EQ(generic.bind(next_path.endpoint()), 0);
        ASSERT_EQ(generic.connect(to), 0); // connected to the server: no queue limit for what the server sends it
        qb::io::udp::socket next(std::move(generic));
        ASSERT_EQ(next.write("burst", 5, qb::io::endpoint{}), 5);
        // Nothing is read of `next` until the server's own buffer refuses an answer.
        ASSERT_TRUE(pump_until([&] {
            return (server.pendingWrite() > 0u && charged_to(fd) >= send_buffer_of(fd)) || server.disconnected_events > 0;
        })) << "the burst never filled the server's buffer: the case proves nothing";
        ASSERT_EQ(server.dropped_writes(), 0u) << "an answer the server's own buffer refused was dropped";

        // While it is full the server waits: the loop runs, the later tries come, and none of them writes.
        const std::size_t writes = server.writes;
        const auto        until  = steady::now() + 200ms;
        while (steady::now() < until) {
            qb::io::async::run(EVRUN_NOWAIT);
            std::this_thread::sleep_for(1ms);
        }
        EXPECT_LE(server.writes - writes, 2u) << "the server wrote into its own full buffer while it waited";
        EXPECT_GT(server.pendingWrite(), 0u);

        // A publish the transport refuses WHOLE -- a datagram past `MaxDatagramSize` -- asks nothing of the loop: no
        // pass comes for it, and the answer kept is not written into the full buffer for it (red, and held by a mutant,
        // where a publish that queued nothing asks its loop all the same: the pass it asks for writes once). A later
        // try that came in these three iterations would write nothing either: the buffer is still full.
        const std::size_t before_it = server.writes;
        server << std::string(qb::io::udp::socket::MaxDatagramSize + 1u, 'x');
        for (int pass = 0; pass < 3; ++pass)
            qb::io::async::run(EVRUN_NOWAIT);
        EXPECT_EQ(server.writes, before_it) << "a publish that queued nothing asked the loop for a write pass";
        ASSERT_GE(charged_to(fd), send_buffer_of(fd)) << "the buffer is no longer full: a later try may have written";
        ASSERT_EQ(server.disconnected_events, 0u);

        // Nor does an expression whose operand's PUT throws after it took one -- a status with a json that is no
        // UTF-8, as a timer may publish at every tick: the transport's guard cut its whole datagram, and nothing of it
        // is queued. An end by unwinding that takes that cut for a seal not its own keeps a take it no longer has and
        // asks: a pass at the next iteration, which writes the answer kept into the full buffer -- at every throw (one
        // write more; held by the mutant whose throwing put keeps the take's flag).
        qb::json no_utf8;
        no_utf8["k"] = std::string("\xff");
        EXPECT_THROW(server << std::string_view("status:") << no_utf8, qb::json::exception) << "the json put did not throw";
        for (int pass = 0; pass < 3; ++pass)
            qb::io::async::run(EVRUN_NOWAIT);
        EXPECT_EQ(server.writes, before_it) << "an expression its operand's throw cut asked the loop for a write pass";
        ASSERT_GE(charged_to(fd), send_buffer_of(fd)) << "the buffer is no longer full: a later try may have written";
        ASSERT_EQ(server.disconnected_events, 0u);

        // The peer reads what it was sent: room in the buffer, which stays charged past its quarter by the other peer.
        std::vector<std::string> got = drain(next), expected;
        for (int i = 0; i < kBurst; ++i)
            expected.push_back(burst_word(i));
        ASSERT_LT(got.size(), expected.size()) << "the whole burst left in one pass: the buffer refused nothing";
        ASSERT_LT(charged_to(fd), send_buffer_of(fd)) << "the buffer is still full once the peer has read";
        ASSERT_FALSE(reported_writable(fd)) << "the server's socket reads writable: a writability would send the rest";
        EXPECT_TRUE(pump_until(
            [&] {
                auto now = drain(next);
                got.insert(got.end(), now.begin(), now.end());
                return got.size() >= expected.size() || server.disconnected_events > 0;
            },
            2000ms))
            << "only " << got.size() << " of the " << kBurst << " answers left: the rest waited for an event that never comes";
        EXPECT_EQ(got, expected);
        EXPECT_EQ(server.dropped_writes(), 0u);
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();
}

// The same wait for the peer a socket is connected to. Linux wakes the sender that peer's full queue refused as the
// peer reads -- and reports it writable only then if less than a quarter of its buffer is charged: with more than a
// quarter held by a third socket that does not read, the wake finds the socket unwritable, nothing is reported, and
// the datagram kept for the peer waited for ever (red with no later try). Named to its peer
// it is tried again at a bounded rate while it stays kept -- 1 ms after it was kept, the wait doubled at each try, 50
// ms at most: 25 writes a second as the waits add up, 12 to 26 taken for it here, where a try at every pass would make
// hundreds -- and leaves within that wait of the peer's read. The waits are the head's own: a datagram that becomes
// the head begins at 1 ms, whatever the one before it had reached, and replaces a try still armed for that one. A pass
// asked with no delay -- a publication -- comes first, and does not wait behind a later try; a publish the transport
// refuses whole is no publication, and asks for none. And an object that ends with a later try armed leaves nothing on
// its loop.
// Mutants: no later try, a wait that never doubles, a try that never finds room, a datagram that leaves keeps the
// head's tries, a pass asked waits behind a later try, a later try armed for a head that has left stands, a publish
// that queued nothing asks its loop all the same.
TEST(UdpDatagramOwnErrors, AnAfUnixObjectTriesItsFullConnectedPeerAgainAtABoundedRate) {
    unix_path           peer_path{"retry-peer"}, third_path{"retry-third"};
    qb::io::udp::socket peer, third;
    ASSERT_EQ(peer.bind_un(peer_path.path), 0);
    ASSERT_EQ(third.bind_un(third_path.path), 0);
    const qb::io::endpoint peer_at = peer_path.endpoint(), third_at = third_path.endpoint();
    qb::io::socket         generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(peer_at), 0) << "errno " << errno;
    descriptors fillers;
    bool        full = false;
    ASSERT_NO_FATAL_FAILURE(fill_queue_of(peer_at, fillers, full));
    if (!full)
        GTEST_SKIP() << "this host queues more datagrams at an AF_UNIX socket than this case fills (net.unix.max_dgram_qlen)";
    qb::io::async::init();
    ASSERT_EQ(timers_armed(), 0) << "the loop holds a timer already: the case's last leg proves nothing";
    std::vector<std::string> left; // what the object has sent its peer, in order
    {
        OutputOnly writer;
        writer.transport() = qb::io::udp::socket(std::move(generic));
        ASSERT_EQ(writer.transport().set_nonblocking(true), 0);
        ASSERT_EQ(writer.transport().set_buffer_size(16384), 0); // a buffer one 4 KiB datagram charges past its quarter
        const int         fd = writer.transport().native_handle();
        const std::string big(4096, 'b');
        // The third socket never reads: it holds what it is sent. Told by what is CHARGED to the writer, never by
        // its writability: the system reports this socket unwritable already, for its peer's full queue -- and that
        // unwritability a read of the peer lifts, with a wake, while less than a quarter of the buffer is charged.
        const auto past_a_quarter = [fd] {
            return 4 * charged_to(fd) > send_buffer_of(fd);
        };
        for (int i = 0; i < 3 && !past_a_quarter(); ++i) {
            ASSERT_NE(writer.publish_to(third_at, big.data(), big.size()), nullptr);
            ASSERT_EQ(writer.write(), static_cast<int>(big.size())) << "errno " << errno;
        }
        ASSERT_TRUE(past_a_quarter()) << "less than a quarter of the writer's buffer is charged: its peer's read wakes it";
        ASSERT_LT(charged_to(fd), send_buffer_of(fd)) << "its own buffer is full: not the peer's refusal";
        const auto passes_for = [](std::chrono::milliseconds window) {
            const auto until = steady::now() + window;
            while (steady::now() < until) {
                qb::io::async::run(EVRUN_NOWAIT);
                std::this_thread::sleep_for(1ms);
            }
        };
        // Passes until the object writes once more: a later try has just been made, and the next one armed.
        const auto until_a_try = [&writer] {
            const std::size_t writes = writer.writes;
            return pump_until([&] { return writer.writes != writes || writer.disconnected_events > 0; }, 1000ms);
        };
        char             octet = 0;
        qb::io::endpoint from;

        // (a) Kept for its peer, the datagram is tried again at a bounded rate.
        ASSERT_NE(writer.publish_to(peer_at, "held", 4), nullptr); // named to its own peer, whose queue is full
        writer.start();
        std::size_t writes = writer.writes;
        passes_for(1000ms);
        EXPECT_GE(writer.writes - writes, 12u) << "the datagram kept for the peer was hardly tried again in a second";
        EXPECT_LE(writer.writes - writes, 26u) << "the writer spun on its peer's full queue";
        EXPECT_GT(writer.pendingWrite(), 0u) << "the datagram left, or was dropped, while the peer was full";
        EXPECT_EQ(writer.dropped_writes(), 0u);
        ASSERT_TRUE(past_a_quarter()) << "less than a quarter of the writer's buffer is charged: its peer's read wakes it";

        // (b) The peer reads one datagram: the kept one leaves, with no writability to tell of the room.
        ASSERT_EQ(peer.read(&octet, 1, from), 1) << "the peer read none of what filled its queue";
        EXPECT_TRUE(pump_until([&] { return writer.pendingWrite() == 0u || writer.disconnected_events > 0; }, 2000ms))
            << "the datagram kept for the peer never left once the peer had read: it waited for a wake that finds the "
               "socket unwritable";
        ASSERT_EQ(writer.disconnected_events, 0u) << "the writer ended as its peer read, system error " << writer.system_error();
        ASSERT_EQ(writer.pendingWrite(), 0u);
        ASSERT_EQ(writer.dropped_writes(), 0u) << "the datagram kept for the peer was dropped";

        // (c) The next head's waits are its own. A datagram is kept until its tries are 50 ms apart; one has just been
        // made; then the peer reads, that datagram is written by hand, and the one queued behind it is kept by a pass
        // the watcher is fed, as a writability the loop reports brings one: nobody's request. It is tried again from
        // 1 ms, five times in 40 ms -- three writes are asked for here, that pass and two tries --, where the try
        // armed for the datagram before it comes some 50 ms later, and that pass is the only write. A LOWER bound in
        // a window of 40 ms: a host that stalls the loop for most of it reads fewer on a correct tree,
        // so the leg is made up to three times, each with the next datagram, and holds when one of them does. A tree
        // that keeps the wait of the head before makes ONE write in that window: its next try is 50 ms away each time.
        left.emplace_back("held");
        std::string kept          = "next", made;
        std::size_t in_the_window = 0;
        ASSERT_NE(writer.publish_to(peer_at, kept.data(), kept.size()), nullptr);
        writer.ready_to_write();
        for (int time = 1; time <= 3 && in_the_window < 3u; ++time) {
            passes_for(250ms);
            ASSERT_GT(writer.pendingWrite(), 0u) << "the peer's queue, full again, did not refuse the next datagram";
            ASSERT_TRUE(until_a_try()) << "the datagram kept for the peer is no longer tried";
            ASSERT_EQ(peer.read(&octet, 1, from), 1);
            ASSERT_EQ(writer.write(), 4) << "errno " << errno; // the datagram kept leaves, by hand
            left.push_back(kept);
            kept = "the" + std::to_string(time); // four octets, as each of them
            ASSERT_NE(writer.publish_to(peer_at, kept.data(), kept.size()), nullptr);
            writer.feed_writability();
            writes = writer.writes;
            passes_for(40ms);
            in_the_window = writer.writes - writes;
            made += " [" + std::to_string(time) + "] " + std::to_string(in_the_window);
            EXPECT_GT(writer.pendingWrite(), 0u);
        }
        EXPECT_GE(in_the_window, 3u) << "the datagram that became the head waited as long as the one before it had; writes in "
                                        "the 40 ms after it was kept, each time the leg was made:"
                                     << made;

        // (d) A pass asked with no delay comes first. That datagram is kept until its tries are 50 ms apart; one has
        // just been made. First, a publish the transport refuses WHOLE asks for nothing: no pass comes for it, and
        // the datagram kept is not tried for it (red where a publish that queued nothing still asks its loop: one write
        // more). A later try that came in those three passes WOULD write -- the writer's own buffer has room, and the
        // try finds it --, so the window from the try to the third pass is timed: past 40 ms (the next try is 50 ms
        // after the last) it says nothing, and the leg is made again, up to three times. Then the peer
        // reads, and a publication asks for a pass: it comes at the loop's next iteration.
        qb::json no_utf8;
        no_utf8["k"] = std::string("\xff"); // a string that is no UTF-8: its put throws part-way
        std::string spent;
        bool        timed = false;
        for (int time = 1; time <= 3 && !timed; ++time) {
            passes_for(250ms);
            ASSERT_TRUE(until_a_try()) << "the datagram kept for the peer is no longer tried";
            const auto began = steady::now();
            writes           = writer.writes;
            writer << std::string(qb::io::udp::socket::MaxDatagramSize + 1u, 'x');
            // ... and so does an expression whose operand's PUT throws after it took one: the transport's guard cut
            // its whole datagram (red where an end by unwinding takes the cut for a seal not its own and asks -- one
            // write more; held by the mutant whose throwing put keeps the take's flag).
            EXPECT_THROW(writer << std::string_view("status:") << no_utf8, qb::json::exception) << "the json put did not throw";
            for (int pass = 0; pass < 3; ++pass)
                qb::io::async::run(EVRUN_NOWAIT);
            const auto window = std::chrono::duration_cast<std::chrono::milliseconds>(steady::now() - began);
            spent += " [" + std::to_string(time) + "] " + std::to_string(window.count()) + " ms";
            timed = window < 40ms;
            if (timed) {
                EXPECT_EQ(writer.writes, writes) << "a publish that queued nothing -- refused whole, or cut by its operand's throw "
                                                    "-- asked the loop for a write pass: the datagram kept was tried for it";
            }
        }
        EXPECT_TRUE(timed) << "the window of the leg passed 40 ms each time it was made, where a later try may write:" << spent;
        ASSERT_EQ(writer.disconnected_events, 0u);
        ASSERT_EQ(peer.read(&octet, 1, from), 1);
        const std::size_t written = writer.bytes_written();
        ASSERT_NE(writer.publish_to(peer_at, "last", 4), nullptr);
        writer.ready_to_write();
        for (int pass = 0; pass < 3; ++pass)
            qb::io::async::run(EVRUN_NOWAIT);
        EXPECT_EQ(writer.bytes_written(), written + 4u) << "the pass a publication asked waited behind a later try of the head";
        left.push_back(kept);
        EXPECT_GT(writer.pendingWrite(), 0u) << "the peer's queue, full again, did not refuse the last datagram";
        EXPECT_EQ(writer.dropped_writes(), 0u);
        EXPECT_EQ(writer.disconnected_events, 0u);

        // (e) The object ends with "last" kept and its later try armed: nothing of it stays on the loop.
        ASSERT_EQ(timers_armed(), 1) << "no later try is armed for the datagram kept: the leg proves nothing";
        writer.end_now();
        EXPECT_EQ(timers_armed(), 0) << "an object that ended left the later try of its kept datagram on its loop";
    }
    std::vector<std::string> got = drain(peer);
    got.erase(std::remove(got.begin(), got.end(), "f"), got.end());
    EXPECT_EQ(got, left) << "what the peer was sent, past what filled its queue";
    qb::io::async::listener::current.clear();
}

// A transport closed while its object is started leaves nothing of that object's request on the loop. `close()`
// empties the queue: the later try armed for the head it held -- a datagram kept for a would-block -- went on waiting,
// fired after the close, found no head and returned; and the count of that head's tries was zeroed by a line of its
// own, which no case witnessed. `close()` now withdraws the request, which zeroes the tries itself. Red at the timer
// where `close()` leaves it on the loop (mutants: the request left on the loop, and a withdrawal that
// keeps the tries). The object is connected to a peer whose queue is full and its datagram named to that peer: kept,
// and tried again later, with nothing else on the loop.
TEST(UdpDatagramOwnErrors, ADatagramTransportClosedWhileItsObjectIsStartedLeavesNoLaterTryOnItsLoop) {
    unix_path           peer_path{"closed-peer"};
    qb::io::udp::socket peer;
    ASSERT_EQ(peer.bind_un(peer_path.path), 0);
    const qb::io::endpoint peer_at = peer_path.endpoint();
    qb::io::socket         generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(peer_at), 0) << "errno " << errno;
    descriptors fillers;
    bool        full = false;
    ASSERT_NO_FATAL_FAILURE(fill_queue_of(peer_at, fillers, full));
    if (!full)
        GTEST_SKIP() << "this host queues more datagrams at an AF_UNIX socket than this case fills (net.unix.max_dgram_qlen)";
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    ASSERT_EQ(timers_armed(), 0) << "the loop holds a timer already: the case proves nothing";
    OutputOnly              writer;
    qb::io::transport::udp &datagrams = writer;
    const auto              tries     = [&datagrams] {
        return static_cast<unsigned>(qb::io::async::detail::write_pass_access::head_tries(datagrams));
    };
    writer.transport() = qb::io::udp::socket(std::move(generic));
    ASSERT_EQ(writer.transport().set_nonblocking(true), 0);
    ASSERT_NE(writer.publish_to(peer_at, "held", 4), nullptr); // named to its own peer, whose queue is full
    writer.start();
    ASSERT_TRUE(pump_until([&] { return tries() != 0u || writer.disconnected_events > 0; }, 2000ms))
        << "the datagram was never kept for a later try: the case proves nothing";
    ASSERT_EQ(writer.disconnected_events, 0u);
    ASSERT_GT(writer.pendingWrite(), 0u);
    ASSERT_EQ(timers_armed(), 1) << "no later try is armed for the datagram kept: the case proves nothing";

    writer.close(); // the transport's: its queue emptied, its socket closed -- and the object still started
    EXPECT_EQ(writer.pendingWrite(), 0u);
    EXPECT_EQ(timers_armed(), 0) << "a transport that was closed left the later try of the head it held on its object's loop";
    EXPECT_EQ(tries(), 0u) << "the head went with the queue and the count of its tries stayed: the next head's first later "
                              "try would wait as long as this one's last";
    writer.halt_watcher(); // the object's own, on a descriptor that is closed now: its owner's to stop
}

// The pass a datagram object asks of its loop is served between two polls of a core's cadence. A core polls its
// sockets at an interval (`CoreInitializer::setIoPollInterval`): a pass in between runs the loop without its backend
// -- timers and pending events, no poll. Here the interval is an hour and the loop is cold: a datagram sent to the
// server stays unread, the proof that no pass polls. What is published outside a read leaves all the same, and a burst
// past one pass too -- 64 datagrams, then the rest, with no poll in between --; and the unread datagram is read once
// the loop polls again (every case ran one poll a pass, and the texts' "its I/O polled in between" was false
// here). Held by the mutants of the request: asked by nothing, no pass after a budget, never
// armed.
TEST(UdpDatagramOwnErrors, AnAfUnixObjectsWritePassIsServedBetweenTwoPollsOfACoresCadence) {
    unix_path server_path{"cadence-srv"}, next_path{"cadence-next"};
    qb::io::async::init();
    struct every_pass_polls_again {
        ~every_pass_polls_again() {
            qb::io::async::listener::current.set_io_poll_interval(qb::duration::zero());
        }
    } const restored;
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        ASSERT_EQ(server.transport().set_buffer_size(65536), 0); // a quarter a few 4 KiB answers pass, room for the burst
        server.start();
        const qb::io::endpoint to = server_path.endpoint(), next_at = next_path.endpoint();
        holders                held{"cadence-hold"};
        ASSERT_NO_FATAL_FAILURE(held.charge(server, to));
        const int fd = server.transport().native_handle();
        ASSERT_FALSE(reported_writable(fd)) << "the server's socket never read unwritable: the case proves nothing";
        ASSERT_LT(charged_to(fd), send_buffer_of(fd)) << "its own buffer is full: not the band where the defect was";
        ASSERT_EQ(server.pendingWrite(), 0u);
        qb::io::socket generic;
        ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
        ASSERT_EQ(generic.bind(next_at), 0);
        ASSERT_EQ(generic.connect(to), 0); // connected to the server: no queue limit for what the server sends it
        qb::io::udp::socket next(std::move(generic));

        qb::io::async::listener::current.set_io_poll_interval(1h);
        if (qb::io::async::listener::current.io_poll_interval_ticks() == 0)
            GTEST_SKIP() << "this host has no counter to hold a poll interval with: every pass polls";
        const auto passes = [](int most) {
            for (int pass = 0; pass < most; ++pass)
                qb::io::async::run(EVRUN_NOWAIT);
        };
        passes(8); // the first may still poll, the loop hot from what came before; it finds nothing, and none does after
        const std::size_t heard = server.received.size();
        ASSERT_EQ(next.write("unread", 6, qb::io::endpoint{}), 6);
        passes(8);
        ASSERT_EQ(server.received.size(), heard) << "the passes poll: the case proves nothing";

        ASSERT_NE(server.publish_to(next_at, "one", 3), nullptr);
        server.ready_to_write();
        passes(8);
        EXPECT_EQ(server.pendingWrite(), 0u) << "a datagram published outside a read waited for the loop's next poll";
        EXPECT_EQ(drain(next), std::vector<std::string>{"one"});

        std::vector<std::string> expected;
        for (int i = 0; i < kBurst; ++i) {
            expected.push_back(burst_word(i));
            ASSERT_NE(server.publish_to(next_at, expected.back().data(), 3), nullptr);
        }
        const std::size_t writes = server.writes;
        server.ready_to_write();
        passes(8);
        EXPECT_EQ(server.writes - writes, static_cast<std::size_t>(kBurst)) << "what a pass left under its budget waited for a poll";
        EXPECT_EQ(drain(next), expected);
        EXPECT_EQ(server.received.size(), heard) << "a pass asked of the loop polled its backend: the legs above proved nothing";

        qb::io::async::listener::current.set_io_poll_interval(qb::duration::zero());
        EXPECT_TRUE(pump_until([&] { return server.received.size() > heard || server.disconnected_events > 0; }, 2000ms))
            << "the datagram sent to the server was never there to read";
        EXPECT_EQ(server.dropped_writes(), 0u);
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();
}

// And by a loop that BLOCKS: a blocking turn (`run(EVRUN_ONCE)`) and a core's park (`run_once_for()`), which wait in
// the backend for as long as nothing is due. A pass asked is due at once: the turn does not wait, and the datagram
// published outside a read is written by it -- with the request never armed it waits for its bound, two seconds here,
// and writes nothing. The later try of an answer kept for the server's own buffer is a deadline too: it ends the park
// of a loop that has nothing else to wake it, and the answers leave once the peer has read (no case ran a blocking turn
// nor a park). Held by mutants of the request -- asked by nothing, never armed -- and, last leg, no later try.
TEST(UdpDatagramOwnErrors, AnAfUnixObjectsWritePassEndsTheWaitOfABlockingTurnAndOfAPark) {
    unix_path server_path{"park-srv"}, next_path{"park-next"};
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        ASSERT_EQ(server.transport().set_buffer_size(16384), 0); // a buffer one 4 KiB answer charges past its quarter
        server.start();
        const qb::io::endpoint to = server_path.endpoint(), next_at = next_path.endpoint();
        holders                held{"park-hold"};
        ASSERT_NO_FATAL_FAILURE(held.charge(server, to));
        const int fd = server.transport().native_handle();
        ASSERT_FALSE(reported_writable(fd)) << "the server's socket never read unwritable: the case proves nothing";
        ASSERT_LT(charged_to(fd), send_buffer_of(fd)) << "its own buffer is full: not the band where the defect was";
        ASSERT_EQ(server.pendingWrite(), 0u);
        qb::io::socket generic;
        ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
        ASSERT_EQ(generic.bind(next_at), 0);
        ASSERT_EQ(generic.connect(to), 0); // connected to the server: no queue limit for what the server sends it
        qb::io::udp::socket next(std::move(generic));

        // A blocking turn, bounded by a timer of the case's own.
        {
            bool       bound_met = false;
            const auto bound     = qb::io::async::scoped_callback([&bound_met] { bound_met = true; }, 2s);
            ASSERT_NE(server.publish_to(next_at, "one", 3), nullptr);
            server.ready_to_write();
            while (server.pendingWrite() != 0u && !bound_met && server.disconnected_events == 0)
                qb::io::async::run(EVRUN_ONCE);
            EXPECT_FALSE(bound_met) << "the blocking turn waited for its bound: the pass asked of the loop did not end its wait";
            EXPECT_EQ(drain(next), std::vector<std::string>{"one"});
        }

        // A park.
        ASSERT_NE(server.publish_to(next_at, "two", 3), nullptr);
        server.ready_to_write();
        auto begun = steady::now();
        for (int turn = 0; turn < 2 && server.pendingWrite() != 0u; ++turn)
            static_cast<void>(qb::io::async::listener::current.run_once_for(2s));
        EXPECT_LT(steady::now() - begun, 1500ms) << "the park lasted its cap: the pass asked of the loop did not end it";
        EXPECT_EQ(drain(next), std::vector<std::string>{"two"});

        // The later try of a kept answer ends a park too. The burst fills the buffer; its peer reads; nothing else
        // can wake the loop.
        ASSERT_EQ(next.write("burst", 5, qb::io::endpoint{}), 5);
        begun = steady::now();
        while (!(server.pendingWrite() > 0u && charged_to(fd) >= send_buffer_of(fd)) && steady::now() - begun < 5s
               && server.disconnected_events == 0)
            static_cast<void>(qb::io::async::listener::current.run_once_for(100ms));
        ASSERT_GT(server.pendingWrite(), 0u) << "the burst never filled the server's buffer: the leg proves nothing";
        std::vector<std::string> got = drain(next), expected;
        for (int i = 0; i < kBurst; ++i)
            expected.push_back(burst_word(i));
        ASSERT_LT(got.size(), expected.size());
        ASSERT_FALSE(reported_writable(fd)) << "the server's socket reads writable: a writability would send the rest";
        begun     = steady::now();
        int turns = 0;
        for (; turns < 64 && got.size() < expected.size() && steady::now() - begun < 3s && server.disconnected_events == 0; ++turns) {
            static_cast<void>(qb::io::async::listener::current.run_once_for(1s));
            auto now = drain(next);
            got.insert(got.end(), now.begin(), now.end());
        }
        EXPECT_EQ(got, expected) << got.size() << " datagrams left a parked loop, " << kBurst << " answers due, in " << turns << " turns";
        EXPECT_LT(steady::now() - begun, 1500ms) << "a park lasted its cap: the later try of the kept answer did not end it";
        EXPECT_EQ(server.dropped_writes(), 0u);
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();
}

// What the destructor of a RETIRED protocol publishes leaves. The protocols `clear_protocols()` retires end once the
// pass they were cleared under has returned -- the read dispatch, or a `protocol_pass()` opened from a timer, an
// actor's event, a call the application makes --, the object's dispatch flag raised around their end as it is around a
// message. Under that flag the object asked its loop for no write pass, on the premise that the write half of a
// dispatch follows: none follows a destructor, and in the band where the socket reads unwritable what it had queued
// waited for the server's next read (red at each leg). `ready_to_write()`, the object's own
// `publish()` and `start()` now ask unless the dispatch of a message is on the stack. Three mutants hold it.
TEST(UdpDatagramOwnErrors, AnAfUnixServerReportedUnwritableWritesWhatARetiredProtocolPublishesAsItEnds) {
    unix_path           server_path{"ending-srv"}, next_path{"ending-next"};
    qb::io::udp::socket next;
    ASSERT_EQ(next.bind_un(next_path.path), 0);
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        ASSERT_EQ(server.transport().set_buffer_size(16384), 0); // a buffer one 4 KiB answer charges past its quarter
        server.start();
        const qb::io::endpoint to = server_path.endpoint(), next_at = next_path.endpoint();
        holders                held{"ending-hold"};
        ASSERT_NO_FATAL_FAILURE(held.charge(server, to));
        const int fd = server.transport().native_handle();
        ASSERT_FALSE(reported_writable(fd)) << "the server's socket never read unwritable: the case proves nothing";
        ASSERT_LT(charged_to(fd), send_buffer_of(fd)) << "its own buffer is full: not the band where the defect was";
        ASSERT_EQ(server.pendingWrite(), 0u);

        using by = PublishesAsItEnds::by;
        std::vector<std::string> got, expected;
        for (const by how : {by::ready_to_write, by::publish, by::start}) {
            const std::string word = how == by::ready_to_write ? "one" : how == by::publish ? "two" : "six";
            SCOPED_TRACE("the ending protocol published \"" + word + "\"");
            auto *const ending = server.switch_protocol<PublishesAsItEnds>(server);
            ASSERT_NE(ending, nullptr);
            ending->how  = how;
            ending->to   = next_at;
            ending->word = word;
            {
                const auto pass = server.protocol_pass(); // as code that runs the protocol outside a read opens one
                ending->armed   = true;
                server.clear_protocols();                                             // retired: a pass is open
                ASSERT_NE(server.switch_protocol<Server::Protocol>(server), nullptr); // the next one, which is kept
                ASSERT_EQ(server.pendingWrite(), 0u) << "the retired protocol ended under the pass";
            } // the pass returns: the retired protocols end, the dispatch flag raised -- and one of them publishes
            ASSERT_GT(server.pendingWrite(), 0u) << "the retired protocol published nothing as it ended";
            expected.push_back(word);
            EXPECT_TRUE(pump_until(
                [&] {
                    auto now = drain(next);
                    got.insert(got.end(), now.begin(), now.end());
                    return got.size() >= expected.size() || server.disconnected_events > 0;
                },
                2000ms))
                << "what a retired protocol published as it ended never left";
            EXPECT_EQ(got, expected);
            // What stayed queued must not leave under the next leg's name: the leg after this one starts clean.
            if (server.pendingWrite() != 0u) {
                next.write("t", 1, to); // a word the server answers nothing to: its read runs the write half
                ASSERT_TRUE(pump_until([&] { return server.pendingWrite() == 0u; }, 2000ms));
                got = expected;
                static_cast<void>(drain(next));
            }
        }
        EXPECT_FALSE(reported_writable(fd)) << "the server's socket read writable again: the legs above proved nothing";
        EXPECT_EQ(server.dropped_writes(), 0u);
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();
}

// What the socket itself answers of a refused send (`udp::socket::write_again()`), one destination at a time: a
// datagram a would-block refused that has room now leaves; the peer the socket is connected to, full, is waited for --
// named, and with no destination, which is that peer --; a third socket, full, is its own refusal alone. The cases
// above hold each through the transport, but for the destination that is empty, which the transport keeps before it
// asks (two mutants, one for the datagram that leaves). Asked through a class derived from the socket: the call is
// the transport's, no application's. And that second send never waits: on a BLOCKING socket with a send timeout it
// waited the timeout a second time, for a queue the first send had just waited for (red: a second and more; held by
// a mutant).
TEST(UdpDatagramOwnErrors, TheSocketTellsWhoseRefusalAWouldBlockWas) {
    unix_path           peer_path{"again-peer"}, third_path{"again-third"};
    qb::io::udp::socket peer, third;
    ASSERT_EQ(peer.bind_un(peer_path.path), 0);
    ASSERT_EQ(third.bind_un(third_path.path), 0);
    const qb::io::endpoint peer_at = peer_path.endpoint(), third_at = third_path.endpoint();
    qb::io::socket         generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(peer_at), 0) << "errno " << errno;
    RefusedSend socket(std::move(generic));
    ASSERT_EQ(socket.set_nonblocking(true), 0);

    bool its_destination = true;
    EXPECT_EQ(socket.write_again("room", 4, third_at, its_destination), 4) << "errno " << errno;
    EXPECT_FALSE(its_destination);
    EXPECT_EQ(drain(third), std::vector<std::string>{"room"}) << "a datagram its destination has room for did not leave";

    descriptors fillers;
    bool        peer_full = false, third_full = false;
    ASSERT_NO_FATAL_FAILURE(fill_queue_of(peer_at, fillers, peer_full));
    ASSERT_NO_FATAL_FAILURE(fill_queue_of(third_at, fillers, third_full));
    if (!peer_full || !third_full)
        GTEST_SKIP() << "this host queues more datagrams at an AF_UNIX socket than this case fills (net.unix.max_dgram_qlen)";
    for (const qb::io::endpoint &to : {peer_at, qb::io::endpoint{}}) {
        SCOPED_TRACE(to.len() != 0 ? "the peer named" : "no destination");
        its_destination = true;
        EXPECT_EQ(socket.write_again("held", 4, to, its_destination), -1);
        EXPECT_TRUE(errno == EAGAIN || errno == EWOULDBLOCK) << "errno " << errno;
        EXPECT_FALSE(its_destination) << "the peer the socket is connected to was taken for another destination";
    }
    its_destination = false;
    EXPECT_EQ(socket.write_again("lost", 4, third_at, its_destination), -1);
    EXPECT_TRUE(errno == EAGAIN || errno == EWOULDBLOCK) << "errno " << errno;
    EXPECT_TRUE(its_destination) << "a third socket's full queue was not told as its own";

    // A blocking socket, with a send timeout of one second: the answer is the same, and comes at once.
    ASSERT_EQ(socket.set_nonblocking(false), 0);
    const timeval patience{1, 0};
    ASSERT_EQ(::setsockopt(socket.native_handle(), SOL_SOCKET, SO_SNDTIMEO, &patience, sizeof(patience)), 0) << "errno " << errno;
    its_destination  = false;
    const auto begun = steady::now();
    const int  ret   = socket.write_again("lost", 4, third_at, its_destination);
    const int  error = errno;
    const auto spent = std::chrono::duration_cast<std::chrono::milliseconds>(steady::now() - begun);
    EXPECT_EQ(ret, -1);
    EXPECT_TRUE(error == EAGAIN || error == EWOULDBLOCK) << "errno " << error;
    EXPECT_TRUE(its_destination) << "a third socket's full queue was not told as its own on a blocking socket";
    EXPECT_LT(spent.count(), 500) << "the second send waited the socket's send timeout";
}

// A sender reported with no address -- an AF_UNIX socket bound to nothing, on Linux --: the kernel writes none, and the
// source is empty, never the previous sender's family and path under a length of 0 (red before).
TEST(UdpDatagramOwnErrors, AnUnboundAfUnixSenderLeavesAnEmptySourceNeverThePreviousOne) {
    unix_path              at{"unbound-at"}, bound_path{"unbound-bound"};
    qb::io::transport::udp receiver;
    ASSERT_EQ(receiver.transport().bind_un(at.path), 0);
    qb::io::udp::socket bound;
    ASSERT_EQ(bound.bind_un(bound_path.path), 0);
    ASSERT_EQ(bound.write("one", 3, at.endpoint()), 3);
    ASSERT_EQ(read_within(receiver), 3);
    ASSERT_EQ(receiver.getSource().af(), AF_UNIX);
    receiver.flush(receiver.pendingRead());

    qb::io::udp::socket unbound;
    ASSERT_TRUE(unbound.init(AF_UNIX));
    ASSERT_EQ(unbound.write("two", 3, at.endpoint()), 3);
    ASSERT_EQ(read_within(receiver), 3);
    EXPECT_EQ(receiver.getSource().len(), 0u);
    EXPECT_NE(receiver.getSource().af(), AF_UNIX) << "the source kept the previous sender's family";
    EXPECT_EQ(receiver.getSource().un_.sun_path[0], '\0') << "the source kept the previous sender's path";
}

/// The datagrams `peer` reads within `budget` while the loop runs, the queue fillers' ("f") left out, until `done()`.
template <typename Done>
[[nodiscard]] std::vector<std::string>
read_past_the_fillers(qb::io::udp::socket &peer, Done &&done, std::chrono::milliseconds budget = 2000ms) {
    std::vector<std::string> got;
    const auto               keep = [&] {
        for (auto &datagram : drain(peer))
            if (datagram != "f")
                got.push_back(std::move(datagram));
    };
    static_cast<void>(pump_until(
        [&] {
            keep();
            return done();
        },
        budget));
    pump_for(50ms);
    keep();
    return got;
}

// A server whose head is KEPT for a would-block -- the peer its socket is connected to is full -- answers that peer
// twice, `*this << "answer"`: two datagrams. The read of the second request kept the place of the first answer for the
// same peer, and the head kept was never retired: the second answer went into the first's record -- one datagram,
// "answeranswer" (red where a datagram had no seal). Held by four seals -- the read, the beginning and the end of each
// answer's expression, and the write of each later try --, which no one mutant removes: the raw transport's case holds
// the read's.
TEST(UdpDatagramOwnErrors, AnAfUnixServersTwoAnswersToOnePeerWhileItsHeadIsKeptAreTwoDatagrams) {
    unix_path           peer_path{"two-peer"}, own_path{"two-own"};
    qb::io::udp::socket peer;
    ASSERT_EQ(peer.bind(peer_path.endpoint()), 0) << "errno " << errno;
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.bind(own_path.endpoint()), 0) << "errno " << errno;
    ASSERT_EQ(generic.connect(peer_path.endpoint()), 0) << "errno " << errno;
    descriptors fillers;
    bool        full = false;
    ASSERT_NO_FATAL_FAILURE(fill_queue_of(peer_path.endpoint(), fillers, full));
    if (!full)
        GTEST_SKIP() << "this host queues more datagrams at an AF_UNIX socket than this case fills (net.unix.max_dgram_qlen)";
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        Server server;
        server.transport() = qb::io::udp::socket(std::move(generic));
        server.start();
        for (int i = 0; i < 2; ++i) {
            const std::size_t asked = server.received.size();
            ASSERT_EQ(peer.write("answer", 6, own_path.endpoint()), 6) << "errno " << errno;
            ASSERT_TRUE(pump_until([&] { return server.received.size() > asked || server.disconnected_events > 0; }))
                << "the server never read the request";
            pump_for(20ms);
            ASSERT_GT(server.pendingWrite(), 0u) << "the answer left, or was dropped, while the peer was full: the case proves nothing";
        }
        EXPECT_EQ(server.dropped_writes(), 0u) << "an answer to the server's own peer was dropped";
        const auto got = read_past_the_fillers(peer, [&] { return server.pendingWrite() == 0u || server.disconnected_events > 0; });
        EXPECT_EQ(got, (std::vector<std::string>{"answer", "answer"})) << "the two answers to one peer are not two datagrams";
        EXPECT_EQ(server.dropped_writes(), 0u);
        EXPECT_EQ(server.disconnected_events, 0u);
    }
}

// What a write-only object publishes to one destination in two statements while its queue cannot drain -- the peer its
// socket is connected to is full, and reports no writability: no write() comes between them -- is two datagrams, in
// ONE iteration: each expression seals (Huly QB-1284). With no seal every publish goes into the last record while the
// queue waits: "ab", one datagram; under its former name the case published them in two iterations, the witness of an
// iteration's seal on Linux, and under that seal two statements of one iteration are "ab" too (held by the two seals of
// an expression together, as the every-system case of a stopped server). Renamed from
// AWriteOnlyObjectsPublishesOfTwoIterationsWhileItsPeerIsFullAreTwoDatagrams.
TEST(UdpDatagramOwnErrors, AWriteOnlyObjectsTwoPublishStatementsWhileItsPeerIsFullAreTwoDatagrams) {
    unix_path           peer_path{"iter-peer"};
    qb::io::udp::socket peer;
    ASSERT_EQ(peer.bind(peer_path.endpoint()), 0) << "errno " << errno;
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(peer_path.endpoint()), 0) << "errno " << errno;
    descriptors fillers;
    bool        full = false;
    ASSERT_NO_FATAL_FAILURE(fill_queue_of(peer_path.endpoint(), fillers, full));
    if (!full)
        GTEST_SKIP() << "this host queues more datagrams at an AF_UNIX socket than this case fills (net.unix.max_dgram_qlen)";
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        OutputOnly              writer;
        qb::io::transport::udp &datagrams = writer; // no destination: the connected peer
        writer.transport()                = qb::io::udp::socket(std::move(generic));
        ASSERT_EQ(writer.transport().set_nonblocking(true), 0);
        ASSERT_NE(datagrams.publish("held", 4), nullptr);
        ASSERT_EQ(writer.write(), -1) << "the peer's full queue did not refuse the datagram, or it was dropped";
        writer.start();
        pump_for(50ms);
        ASSERT_GT(writer.pendingWrite(), 0u);
        const std::size_t writes = writer.writes;
        writer << std::string_view("a");
        writer << std::string_view("b"); // the same iteration: no loop between them
        ASSERT_EQ(writer.writes, writes) << "a write between the two publishes: the case proves nothing of the expression's seals";
        EXPECT_EQ(writer.pendingWrite(), queued_size_of(4) + 2 * queued_size_of(1)) << "two statements went into one record";
        const auto got = read_past_the_fillers(peer, [&] { return writer.pendingWrite() == 0u || writer.disconnected_events > 0; });
        EXPECT_EQ(got, (std::vector<std::string>{"held", "a", "b"}));
        EXPECT_EQ(writer.dropped_writes(), 0u);
        EXPECT_EQ(writer.disconnected_events, 0u);
    }
}

// A write-only object whose queue has no room for what it publishes ends -- even when its socket reports no
// writability and nothing asks a pass of its loop: an AF_UNIX socket with no destination, charged past a quarter of its
// buffer by a peer that does not read, idle. The end is the event `disconnect()` feeds the watcher; a watcher STARTED
// again after it -- `output<>`'s writability, `start(fd, events)` -- clears it, and nothing would dispatch the object
// again. The order of the end and `ready_to_write()` in `publish()` was this case's question: a publish refused
// never asks writability (a builder refused asks nothing: what it took was cut), and the mutant that holds the
// case asks it after the end -- in the expression's end, `detail::datagram_builder`. The case is that mutant's
// witness.
TEST(UdpDatagramOwnErrors, AWriteOnlyObjectPastItsCapEndsOnASocketThatReportsNoWritability) {
    unix_path           reader_path{"cap-reader"};
    qb::io::udp::socket reader;
    ASSERT_EQ(reader.bind(reader_path.endpoint()), 0) << "errno " << errno;
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(reader_path.endpoint()), 0) << "errno " << errno;
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        OutputOnly writer;
        writer.transport() = qb::io::udp::socket(std::move(generic));
        ASSERT_EQ(writer.transport().set_buffer_size(16384), 0); // a buffer two 4 KiB datagrams charge past its quarter
        writer.start();
        const int         fd = writer.transport().native_handle();
        const std::string chunk(4096, 'c');
        for (int i = 0; i < 8 && reported_writable(fd); ++i) {
            writer << chunk;
            ASSERT_TRUE(pump_until([&] { return writer.pendingWrite() == 0u || writer.disconnected_events > 0; }))
                << "a datagram to the connected peer never left";
        }
        ASSERT_FALSE(reported_writable(fd)) << "the writer's socket still reads writable: the case proves nothing";
        ASSERT_TRUE(pump_until([&] { return !writer.is_writing(); }, 2000ms)) << "the writer watches writability with nothing queued";
        ASSERT_TRUE(writer.watching());
        ASSERT_EQ(writer.disconnected_events, 0u);
        writer.set_max_write_buffer_size(64); // under one record: no room for any datagram
        writer << std::string_view("capped");
        EXPECT_EQ(writer.pendingWrite(), 0u);
        EXPECT_FALSE(writer.is_connected()) << "the queue had no room for the datagram, and the publish did not end the object";
        EXPECT_TRUE(pump_until([&] { return writer.disconnected_events > 0; }, 1000ms))
            << "the object never ended: the event that ends it was dropped, and its socket reports no writability";
        EXPECT_EQ(writer.disconnection_reason(), static_cast<int>(qb::io::async::event::disconnect_reason::buffer_overflow));
    }
}

/// A write-only object over an AF_UNIX socket that reports NO writability -- connected to a peer that does not read,
/// its buffer charged past a quarter (the case above) --, idle, its watcher started: `ends(writer)` publishes, and the
/// object must END, for `reason`. The end is the event `disconnect()` feeds the watcher, which a watcher STARTED again
/// after it drops (`output<>`'s writability): nothing would dispatch the object again.
template <typename Ends>
void
a_write_only_object_that_reports_no_writability_ends(Ends &&ends, qb::io::async::event::disconnect_reason reason) {
    unix_path           reader_path{"end-reader"};
    qb::io::udp::socket reader;
    ASSERT_EQ(reader.bind(reader_path.endpoint()), 0) << "errno " << errno;
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(reader_path.endpoint()), 0) << "errno " << errno;
    qb::io::async::init();
    const clears_the_listener when_the_shape_ends;
    OutputOnly                writer;
    writer.transport() = qb::io::udp::socket(std::move(generic));
    ASSERT_EQ(writer.transport().set_buffer_size(16384), 0); // a buffer two 4 KiB datagrams charge past its quarter
    writer.start();
    const int         fd = writer.transport().native_handle();
    const std::string chunk(4096, 'c');
    for (int i = 0; i < 8 && reported_writable(fd); ++i) {
        writer << chunk;
        ASSERT_TRUE(pump_until([&] { return writer.pendingWrite() == 0u || writer.disconnected_events > 0; }))
            << "a datagram to the connected peer never left";
    }
    ASSERT_FALSE(reported_writable(fd)) << "the writer's socket still reads writable: the case proves nothing";
    ASSERT_TRUE(pump_until([&] { return !writer.is_writing(); }, 2000ms)) << "the writer watches writability with nothing queued";
    ASSERT_TRUE(writer.watching());
    ASSERT_EQ(writer.disconnected_events, 0u);
    ends(writer);
    EXPECT_TRUE(pump_until([&] { return writer.disconnected_events > 0; }, 1000ms))
        << "the object never ended: the event that ends it was dropped, and its socket reports no writability";
    EXPECT_EQ(writer.disconnection_reason(), static_cast<int>(reason));
}

// An operand that publishes a datagram the write-buffer cap refuses, inside an expression whose head it
// split -- `writer << "a" << g()`, `g()` publishing to a queue at its cap: the inner expression's construction seals
// "a", a datagram of its own; its refusal ends the object (`disconnect()` feeds the end's event); the outer's next
// operand is refused for that end. An outer end that asked for a queue larger than at its construction found one -- "a"
// -- and asked for writability: `output<>` STARTED its watcher, which dropped the end's event, and on a socket that
// reports no writability the object never ended. A builder that was refused asks nothing, and the
// writability the inner one asks for what its seal completed comes before the end it feeds.
TEST(UdpDatagramOwnErrors, AWriteOnlyObjectEndsWhenANestedPublishPastItsCapSplitsAnExpression) {
    a_write_only_object_that_reports_no_writability_ends(
        [](OutputOnly &writer) {
            writer.set_max_write_buffer_size(queued_size_of(1)); // room for "a" alone
            const auto publishes_past_the_cap = [&]() -> std::string_view {
                writer << std::string_view("z"); // the queue at its cap: refused, the object ends
                return "b";
            };
            writer << std::string_view("a") << publishes_past_the_cap();
            EXPECT_EQ(writer.pendingWrite(), queued_size_of(1)) << "the head the nested publish split off is not queued alone";
            EXPECT_FALSE(writer.is_connected()) << "the nested publish past the cap did not end the object";
        },
        qb::io::async::event::disconnect_reason::buffer_overflow);
}

// An expression, and a builder held by name, whose object BEGINS TO END after the builder took its operand: `(writer <<
// "x", writer.disconnect());` and `{ auto &&d = publish(); d << "y"; writer.disconnect(); }` -- an end that asked for
// writability there (the queue was larger than at the construction) STARTED the watcher and dropped the end's event:
// the object never ended, in each shape. Nothing is asked of an object that is ending (held by a mutant whose end asks
// of it).
TEST(UdpDatagramOwnErrors, AWriteOnlyObjectThatBeginsToEndInAnExpressionEndsOnASocketThatReportsNoWritability) {
    {
        SCOPED_TRACE("(writer << x, writer.disconnect())");
        a_write_only_object_that_reports_no_writability_ends(
            [](OutputOnly &writer) {
                (writer << std::string_view("x"), writer.disconnect());
                EXPECT_FALSE(writer.is_writing()) << "the end of an expression asked writability of an object that was ending";
            },
            qb::io::async::event::disconnect_reason::user_initiated);
    }
    {
        SCOPED_TRACE("a builder held by name, then writer.disconnect() in its scope");
        a_write_only_object_that_reports_no_writability_ends(
            [](OutputOnly &writer) {
                {
                    auto &&datagram = static_cast<qb::io::async::output<OutputOnly> &>(writer).publish();
                    datagram << std::string_view("y");
                    writer.disconnect();
                }
                EXPECT_FALSE(writer.is_writing()) << "the end of a builder held by name asked writability of an object that was ending";
            },
            qb::io::async::event::disconnect_reason::user_initiated);
    }
}
#endif

#if !defined(_WIN32) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// The write pass an object asked of its loop ends with the object: disposed, destroyed or stopped, it leaves nothing
// on the loop -- no watcher that would fire for an object that ended (the request is the object's own, never a
// callback that outlives it; two mutants; "nothing stays on its loop" is held for stop() as for dispose() -- two
// mutants more). An async server and a write-only object, each with a datagram queued and a
// pass asked -- a timer of the loop, counted there. And an object that is not started asks nothing of its loop: one
// that never opened its transport, one that is stopped, one that has ended made the request and armed it, for a fire
// that fed nothing (red at each leg; a mutant holds it) -- `start()` asks for what is queued. A pass
// asked comes to a watcher stopped behind the object's back: it writes nothing (a mutant holds it).
//
// What this case witnesses and what it does not. Its assertions count the loop's timers: on a tree
// that has no request at all they fail at their premise -- "asked its loop for no write pass" --, which says nothing
// of the request's end; the mutants above are what holds each line of it, one at a time.
TEST(UdpDatagramOwnErrors, ADatagramObjectThatEndsLeavesNoWritePassAskedOfItsLoop) {
    unix_path           server_path{"ends-srv"}, writer_path{"ends-writer"}, reader_path{"ends-reader"};
    qb::io::udp::socket reader;
    ASSERT_EQ(reader.bind_un(reader_path.path), 0);
    const qb::io::endpoint reader_at = reader_path.endpoint();
    qb::io::async::init();
    ASSERT_EQ(timers_armed(), 0) << "the loop holds a timer already: the case proves nothing";
    {
        Server server;
        ASSERT_NE(server.publish_to(reader_at, "u", 1), nullptr);
        server.ready_to_write(); // its transport never opened: nothing to ask a loop for
        EXPECT_EQ(timers_armed(), 0) << "a server that never opened its transport asked its loop for a write pass";
    }
    {
        OutputOnly writer;
        ASSERT_NE(writer.publish_to(reader_at, "v", 1), nullptr);
        writer.ready_to_write();
        EXPECT_EQ(timers_armed(), 0) << "a writer that never opened its transport asked its loop for a write pass";
    }
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        server.start();
        server.stop();
        ASSERT_NE(server.publish_to(reader_at, "x", 1), nullptr);
        server.ready_to_write(); // stopped: nothing is asked
        EXPECT_EQ(timers_armed(), 0) << "a stopped server asked its loop for a write pass";
        server.start(); // asks a pass for what was queued meanwhile: the head is named to an AF_UNIX destination
        ASSERT_EQ(timers_armed(), 1) << "the server asked its loop for no write pass: the case proves nothing";
        server.stop();
        EXPECT_EQ(timers_armed(), 0) << "a server that stopped left a write pass asked of its loop";
        server.start();
        ASSERT_EQ(timers_armed(), 1) << "the server asked its loop for no write pass: the case proves nothing";
        server.end_now();
        EXPECT_EQ(server.disconnected_events, 1u);
        EXPECT_EQ(timers_armed(), 0) << "a server that ended left a write pass asked of its loop";
        ASSERT_NE(server.publish_to(reader_at, "x", 1), nullptr);
        server.ready_to_write(); // ended: nothing is asked
        EXPECT_EQ(timers_armed(), 0) << "a server that ended asked its loop for a write pass";
    }
    {
        OutputOnly writer;
        ASSERT_EQ(writer.transport().bind_un(writer_path.path), 0);
        ASSERT_NE(writer.publish_to(reader_at, "y", 1), nullptr);
        writer.start(); // asks a pass: a datagram named to an AF_UNIX destination is queued
        ASSERT_EQ(timers_armed(), 1) << "the writer asked its loop for no write pass: the case proves nothing";
        writer.stop();
        EXPECT_EQ(timers_armed(), 0) << "a writer that stopped left a write pass asked of its loop";
        writer.start();
        ASSERT_EQ(timers_armed(), 1) << "the writer asked its loop for no write pass: the case proves nothing";
        writer.end_now();
        EXPECT_EQ(writer.disconnected_events, 1u);
        EXPECT_EQ(timers_armed(), 0) << "a writer that ended left a write pass asked of its loop";
        ASSERT_NE(writer.publish_to(reader_at, "y", 1), nullptr);
        writer.ready_to_write(); // ended, its transport closed: nothing is asked
        EXPECT_EQ(timers_armed(), 0) << "a writer that ended asked its loop for a write pass";
    }
    {
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init(AF_UNIX));
        ASSERT_NE(writer.publish_to(reader_at, "z", 1), nullptr);
        writer.start();
        ASSERT_EQ(timers_armed(), 1) << "the writer asked its loop for no write pass: the case proves nothing";
    } // destroyed with its pass asked
    EXPECT_EQ(timers_armed(), 0) << "a writer that was destroyed left a write pass asked of its loop";
    {
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init(AF_UNIX));
        ASSERT_NE(writer.publish_to(reader_at, "w", 1), nullptr);
        writer.start();
        writer.halt_watcher(); // its watcher stopped, not the object: the pass it asked still comes
        ASSERT_EQ(timers_armed(), 1) << "the writer asked its loop for no write pass: the case proves nothing";
        for (int pass = 0; pass < 3; ++pass)
            qb::io::async::run(EVRUN_NOWAIT);
        EXPECT_EQ(writer.writes, 0u) << "an object whose watcher is stopped wrote: the pass it had asked was made all the same";
        EXPECT_EQ(timers_armed(), 0);
    }
    EXPECT_LE(qb::io::socket::handle_read_ready(reader.native_handle(), 1ms), 0) << "a datagram of an object that ended or stopped was written";
    qb::io::async::listener::current.clear();
}

// An object's own `write()` that throws -- an application's override, which the async layer calls -- is contained by
// its caller from the pass's second datagram as from its first: the object goes on, and its queue leaves. Written on
// by a function declared `noexcept`, that second call ended the process (red: the process
// is terminated; a mutant holds it too).
TEST(UdpDatagramOwnErrors, AnObjectsOwnWriteThatThrowsMidPassIsContainedAsFromItsFirstDatagram) {
    unix_path           reader_path{"throw-reader"};
    qb::io::udp::socket reader;
    ASSERT_EQ(reader.bind_un(reader_path.path), 0);
    qb::io::async::init();
    {
        ThrowingOutput writer;
        ASSERT_TRUE(writer.transport().init(AF_UNIX));
        for (char const *word : {"one", "two", "six"})
            ASSERT_NE(writer.publish_to(reader_path.endpoint(), word, 3), nullptr);
        writer.start();
        std::vector<std::string> got;
        EXPECT_TRUE(pump_until(
            [&] {
                char             buffer[16];
                qb::io::endpoint from;
                while (qb::io::socket::handle_read_ready(reader.native_handle(), 1ms) > 0) {
                    const int n = reader.read(buffer, sizeof(buffer), from);
                    if (n < 0)
                        break;
                    got.emplace_back(buffer, static_cast<std::size_t>(n));
                }
                return got.size() >= 3u || writer.disconnected_events > 0;
            },
            2000ms))
            << "only " << got.size() << " of the three datagrams left after the object's write() threw";
        EXPECT_EQ(got, (std::vector<std::string>{"one", "two", "six"}));
        EXPECT_EQ(writer.writes, 4u) << "one call threw, three wrote";
        EXPECT_EQ(writer.disconnected_events, 0u);
    }
    qb::io::async::listener::current.clear();
}
#endif

// ---- what a publish refuses, and what a close drops, leave nothing behind (every system) ----------------------------

// An operand a server's own publish (`server << x`) refuses whole queues nothing, and no datagram leaves for it. The
// transport's proxy removed the record it had begun for it (Huly QB-304); `io<>::publish()` then named `out()` a
// second time, to return it, and that `out()` began another record, with no payload: an EMPTY datagram was sent to
// the destination. Red there, on Linux and on Windows, at each of the two refusals (a mutant too). And what refused
// it decides what follows (red where it did not, on Linux and on Windows): past `MaxDatagramSize` the server goes
// on, and no write pass runs nor `eos` comes for a publish that queued nothing (it asked for writability first;
// nothing is queued, which no end asks for); past the write-buffer cap the server
// ends, `buffer_overflow` (it was dropped in silence: two mutants).
TEST(UdpDatagramOwnErrors, AnOperandAServersOwnPublishRefusesLeavesNoEmptyDatagram) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        an_operand_its_publish_refuses_leaves_nothing(server, peer);
    }
    qb::io::async::listener::current.clear();
}

// The same through a write-only object: `output<>::publish()` named `out()` a second time too (red there; a
// mutant), asked for writability before it looked at its operands (a mutant) and went on past the cap's
// refusal (two mutants).
TEST(UdpDatagramOwnErrors, AnOperandAnOutputOnlyObjectsOwnPublishRefusesLeavesNoEmptyDatagram) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        an_operand_its_publish_refuses_leaves_nothing(writer, peer);
    }
    qb::io::async::listener::current.clear();
}

// A server whose queue has no room for the datagram published ends for it, `buffer_overflow` -- the documented rule,
// on the one path that did not follow it. The transport refuses any append that would leave the queue past its cap,
// so the queue reads AT its cap only on an exact fit: under it by less than a record, `io<>::publish()` admitted the
// publish, the transport refused its operand, and nothing followed -- nothing queued, nothing counted, no event, the
// server connected, and the same for every publish after it. Red there, on Linux and on Windows
// (mutants: the queue's refusal taken for the datagram's; io<>'s publish that goes on past it).
TEST(UdpDatagramOwnErrors, AServerWhoseQueueHasNoRoomForTheDatagramPublishedEnds) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        a_datagram_its_queue_has_no_room_for_ends_the_object(server, peer);
    }
    qb::io::async::listener::current.clear();
}

// The same for a write-only object (red as above; two mutants).
TEST(UdpDatagramOwnErrors, AnOutputOnlyObjectWhoseQueueHasNoRoomForTheDatagramPublishedEnds) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        a_datagram_its_queue_has_no_room_for_ends_the_object(writer, peer);
    }
    qb::io::async::listener::current.clear();
}

// The same refusal met by a datagram already under construction, and in the middle of one publish: the server ends,
// and the WHOLE datagram is cut -- nothing of it leaves at the restart, and what is published then leaves alone.
// Red where the refusal is silent, on Linux and on Windows, at the first shape (mutants: the queue's refusal taken
// for the datagram's, io<>'s publish that goes on past it, and io<>'s publish appending the operands after the one
// that ends the server). A refusal that keeps what the datagram held -- a mutant -- sends it at the restart, glued
// to the next publish ("abchello"), and the case is red under it.
TEST(UdpDatagramOwnErrors, AnOperandPastAServersWriteCapEndsItAndCutsItsWholeDatagram) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        an_operand_past_the_cap_ends_the_object_and_cuts_its_whole_datagram<Server, qb::io::async::io<Server>>(server, peer);
    }
    qb::io::async::listener::current.clear();
}

// The same for a write-only object (red where the refusal is silent or keeps what was held; three mutants).
TEST(UdpDatagramOwnErrors, AnOperandPastAnOutputOnlyObjectsWriteCapEndsItAndCutsItsWholeDatagram) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        an_operand_past_the_cap_ends_the_object_and_cuts_its_whole_datagram<OutputOnly, qb::io::async::output<OutputOnly>>(writer, peer);
    }
    qb::io::async::listener::current.clear();
}

#endif // QB_DATAGRAM_CASES == 1 (its last section is the file's)

#if QB_DATAGRAM_CASES == 2 // datagram-expression

// ---- a datagram is what is appended for one destination between two seals; whole or not at all --------------------
// ---- on an async object, what ONE publish expression appends -------------------------------------------------------

// A server's datagram is what one publish expression appends, whole or not at all: the shared body above (renamed
// from AServersDatagramIsWhatOneIterationPublishesWholeOrNotAtAll: red where a datagram is its iteration's, on
// Linux and on Windows).
TEST(UdpDatagramOwnErrors, AServersDatagramIsOnePublishExpressionWholeOrNotAtAll) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        a_datagram_is_one_publish_expression_whole_or_not_at_all<Server, qb::io::async::io<Server>>(server, peer);
    }
    qb::io::async::listener::current.clear();
}

// The same for a write-only object, which reads nothing: only its own expressions seal what it publishes (renamed
// from AWriteOnlyObjectsDatagramIsWhatOneIterationPublishesWholeOrNotAtAll).
TEST(UdpDatagramOwnErrors, AWriteOnlyObjectsDatagramIsOnePublishExpressionWholeOrNotAtAll) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        a_datagram_is_one_publish_expression_whole_or_not_at_all<OutputOnly, qb::io::async::output<OutputOnly>>(writer, peer);
    }
    qb::io::async::listener::current.clear();
}

/// The shapes of `a_json_that_throws_cuts_the_datagram_it_was_appended_to()`, each with its trace.
constexpr std::pair<json_shape, char const *> kJsonShapes[] = {
    {json_shape::alone, "object << j, nothing under construction"},
    {json_shape::after_operands, "object << \"ab\" << j"},
    {json_shape::in_publish, "publish(\"ab\", j)"},
};

// A json a server's publish throws in cuts its datagram (red with no cut, on Linux and on Windows; the third
// shape and the write pass for nothing red under an iteration's seal). Written `object << j`: MSVC's C2666 witness.
TEST(UdpDatagramOwnErrors, AJsonThatThrowsInAServersPublishCutsItsDatagram) {
    for (const auto &[shape, what] : kJsonShapes) {
        SCOPED_TRACE(what);
        qb::io::async::init();
        const clears_the_listener when_the_shape_ends;
        qb::io::transport::udp    peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        a_json_that_throws_cuts_the_datagram_it_was_appended_to<Server, qb::io::async::io<Server>>(server, peer, shape);
    }
}

// The same for a write-only object (red with no cut, on Linux and on Windows; under an iteration's seal as above).
TEST(UdpDatagramOwnErrors, AJsonThatThrowsInAWriteOnlyObjectsPublishCutsItsDatagram) {
    for (const auto &[shape, what] : kJsonShapes) {
        SCOPED_TRACE(what);
        qb::io::async::init();
        const clears_the_listener when_the_shape_ends;
        qb::io::transport::udp    peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        a_json_that_throws_cuts_the_datagram_it_was_appended_to<OutputOnly, qb::io::async::output<OutputOnly>>(writer, peer, shape);
    }
}

// A server's datagram built before its end, and before its start, is sealed there (red with no seal).
TEST(UdpDatagramOwnErrors, AServersDatagramBuiltBeforeItEndsOrStartsIsSealedThere) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        a_datagram_built_before_its_object_ends_or_starts_is_sealed_there(server, peer);
    }
    qb::io::async::listener::current.clear();
}

// The same for a write-only object (red with no seal).
TEST(UdpDatagramOwnErrors, AWriteOnlyObjectsDatagramBuiltBeforeItEndsOrStartsIsSealedThere) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        a_datagram_built_before_its_object_ends_or_starts_is_sealed_there(writer, peer);
    }
    qb::io::async::listener::current.clear();
}

// A server's publish() with no operand at the cap's edge ends the server (red where it begins a record past the cap).
TEST(UdpDatagramOwnErrors, AServersPublishWithNoOperandAtTheCapsEdgeEndsIt) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        a_publish_with_no_operand_at_the_caps_edge_ends_the_object<Server, qb::io::async::io<Server>>(server, peer);
    }
    qb::io::async::listener::current.clear();
}

// The same for a write-only object (red where it begins a record past the cap).
TEST(UdpDatagramOwnErrors, AWriteOnlyObjectsPublishWithNoOperandAtTheCapsEdgeEndsIt) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        a_publish_with_no_operand_at_the_caps_edge_ends_the_object<OutputOnly, qb::io::async::output<OutputOnly>>(writer, peer);
    }
    qb::io::async::listener::current.clear();
}

/// A server bound on the IPv4 loopback, and a peer that sends it `request` and reads what comes back: what the server
/// answers within 500 ms of handling it.
inline void
ask_the_server(Server &server, qb::io::transport::udp &peer, std::string_view request) {
    const std::size_t asked = server.received.size();
    const auto        to    = qb::io::endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());
    ASSERT_EQ(peer.transport().write(request.data(), request.size(), to), static_cast<int>(request.size()));
    ASSERT_TRUE(pump_until([&] { return server.received.size() > asked || server.disconnected_events > 0; }))
        << "the server never handled \"" << request << "\"";
    pump_for(50ms); // the dispatch's write half, and a write pass, have run
}

// A handler that THROWS after it began its answer through the raw transport (`out() << "HDR:"`, then a throw): nothing
// of that answer leaves -- kept queued, "HDR:" would be sent by the dispatch's write half, an answer cut short --
// the server goes on (Huly QB-1283), and its next answer, to the next datagram, leaves whole (red where the throw's
// containment does not cut the answer, on Linux and on Windows; a mutant too). An answer begun with `*this << "HDR:"`
// is a datagram of its own, complete before the throw
// (the next case) -- what the containment cuts is a raw build left open.
TEST(UdpDatagramOwnErrors, WhatAServersHandlerBeganBeforeItThrewNeverLeaves) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        ASSERT_NO_FATAL_FAILURE(ask_the_server(server, peer, "throw"));
        EXPECT_EQ(server.pendingWrite(), 0u) << "the answer the handler began before it threw stayed queued";
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "the answer the handler began before it threw left";
        ASSERT_EQ(server.disconnected_events, 0u) << "the server ended on its handler's exception";
        ASSERT_NO_FATAL_FAILURE(ask_the_server(server, peer, "answer"));
        EXPECT_EQ(datagram_within(peer, 1000ms), "answer") << "the answer to the next datagram";
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>");
        EXPECT_EQ(server.disconnected_events, 0u);
    }
    qb::io::async::listener::current.clear();
}

// A handler that PUBLISHED, in a statement of its own, and then throws: that statement is a datagram, complete at its
// end, and it leaves -- the throw concerns what follows it (Huly QB-1284: two statements, two datagrams). An
// iteration's seal cuts it with the rest of its iteration (red there, on Linux and on Windows; a mutant: a builder
// that seals nothing at its end leaves it open for the containment's cut).
TEST(UdpDatagramOwnErrors, WhatAServersHandlerPublishedBeforeItThrewLeavesWhole) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        ASSERT_NO_FATAL_FAILURE(ask_the_server(server, peer, "throw-published"));
        ASSERT_EQ(server.disconnected_events, 0u) << "the server ended on its handler's exception";
        EXPECT_EQ(datagram_within(peer, 1000ms), "HDR:") << "the datagram the handler completed before it threw";
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>");
        ASSERT_NO_FATAL_FAILURE(ask_the_server(server, peer, "answer"));
        EXPECT_EQ(datagram_within(peer, 1000ms), "answer") << "the answer to the next datagram";
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>");
        EXPECT_EQ(server.disconnected_events, 0u);
    }
    qb::io::async::listener::current.clear();
}

// A handler that throws BEFORE it publishes anything cuts nothing and refuses nothing -- the publish
// of a later event of the same iteration to the same peer leaves whole. One iteration, deterministically: a timer's
// callback has the request sent and the server's watcher fed its readability -- dispatched in the same iteration, after
// the callback -- and defers the heartbeat to the tail of that iteration. `published_before`: the callback first
// publishes a datagram the transport refuses (past `MaxDatagramSize`): the object has published in the iteration, and
// queued nothing -- the read's dispatch then has nothing to write, and a write, a seal of its own, does not come.
inline void
a_handler_that_throws_before_it_publishes_refuses_nothing(bool const published_before) {
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    qb::io::transport::udp    peer;
    ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
    Server server;
    ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
    server.start();
    pump_for(20ms);
    const auto   to            = qb::io::endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());
    unsigned int iterations[2] = {0, 0};
    bool         ran[2]        = {false, false};
    bool         readable      = false;
    std::size_t  queued        = 0;
    qb::io::async::callback(
        [&] {
            iterations[0] = qb::io::async::listener::current.loop().iteration();
            ran[0]        = true;
            if (published_before)
                server << std::string(qb::io::udp::socket::MaxDatagramSize + 1u, 'x'); // a publish of this iteration
            queued = server.pendingWrite();
            static_cast<void>(peer.transport().write("throw-early", 11, to));
            readable = qb::io::socket::handle_read_ready(server.transport().native_handle(), 1000ms) > 0;
            server.feed_readability(); // the request: read and handled in this iteration, after this callback
            qb::io::async::defer([&] {
                iterations[1] = qb::io::async::listener::current.loop().iteration();
                ran[1]        = true;
                server << std::string_view("heartbeat"); // to the reply target: the sender of the request
            });
        },
        5ms);
    ASSERT_TRUE(pump_until([&] { return ran[1]; }, 2000ms)) << "the iteration never ran";
    ASSERT_TRUE(readable) << "the request never reached the server: the case proves nothing";
    ASSERT_EQ(server.received, std::vector<std::string>{"throw-early"}) << "the request was not handled in the iteration";
    ASSERT_EQ(iterations[0], iterations[1]) << "the heartbeat was published in another iteration: the case proves nothing";
    ASSERT_EQ(queued, 0u) << "something was queued before the request: the read's dispatch writes it, and its write seals";
    ASSERT_EQ(server.disconnected_events, 0u) << "the server ended on its handler's exception";
    EXPECT_TRUE(pump_until([&] { return server.pendingWrite() == 0u || server.disconnected_events > 0; }));
    EXPECT_EQ(datagram_within(peer, 1000ms), "heartbeat") << "the publish after a handler that threw before publishing was refused";
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>");
    EXPECT_EQ(server.dropped_writes(), 0u);
}

// The plain shape: the throw, then a publish of the same iteration to the same peer -- the
// heartbeat leaves. It leaves under an iteration's seal too (green there): the heartbeat is the iteration's first
// publish, and its iteration's seal clears the mark the throw's containment stored.
TEST(UdpDatagramOwnErrors, AHandlerThatThrowsBeforeItPublishesRefusesNothingOfItsIteration) {
    a_handler_that_throws_before_it_publishes_refuses_nothing(false);
}

// The same, the object having published earlier in that iteration a datagram the transport refused: under an
// iteration's seal the mark was kept, nothing was queued for the read's dispatch to write -- its write would have
// sealed --, and the heartbeat was refused (`EMSGSIZE`, in silence; red there, on Linux and on Windows). An earlier
// publish that QUEUED left the heartbeat whole under that seal: the dispatch wrote it, and `write()` sealed (green
// there). A publish expression seals at its beginning: nothing outlives the expression that
// cut.
TEST(UdpDatagramOwnErrors, AHandlerThatThrowsBeforeItPublishesRefusesNothingAfterAPublishOfItsIteration) {
    a_handler_that_throws_before_it_publishes_refuses_nothing(true);
}

// examples/02-io/04-udp.cpp's answer, `*this << "Response to: " << text << Protocol::end`, with a text past
// `MaxDatagramSize`: nothing of it leaves -- with no cut "Response to: \n" left, the prefix and the end with no text
// (red there, on Linux and on Windows) -- and the server goes on: its next answer leaves whole. The end, published
// after the text in the same dispatch, is refused by the cut (a mutant holds it); the read
// of the next datagram seals it.
TEST(UdpDatagramOwnErrors, AnAnswerWhoseTextIsTooLongSendsNothingNotEvenItsEnd) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        ASSERT_NO_FATAL_FAILURE(ask_the_server(server, peer, "too-long"));
        EXPECT_EQ(server.pendingWrite(), 0u) << "something of the answer whose text was too long stayed queued";
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "something of the answer whose text was too long left";
        ASSERT_EQ(server.disconnected_events, 0u) << "the server ended for one datagram's refusal";
        ASSERT_NO_FATAL_FAILURE(ask_the_server(server, peer, "answer"));
        EXPECT_EQ(datagram_within(peer, 1000ms), "answer") << "the answer to the next datagram";
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>");
        EXPECT_EQ(server.dropped_writes(), 0u);
    }
    qb::io::async::listener::current.clear();
}

// A handler's answer `*this << "HDR:" << body` whose body passes the write-buffer cap: nothing of it leaves, and the
// server ends (`buffer_overflow`) -- kept, "HDR:" would leave first, in the dispatch that ended the server
// (red where a refusal keeps what its datagram held, on Linux and on Windows; a mutant too).
TEST(UdpDatagramOwnErrors, AnAnswerWhoseBodyPassesTheCapSendsNothingAndEndsTheServer) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.set_max_write_buffer_size(queued_size_of(8) + 8); // "HDR:" fits, and not with the body
        server.start();
        ASSERT_NO_FATAL_FAILURE(ask_the_server(server, peer, "past-cap"));
        ASSERT_TRUE(pump_until([&] { return server.disconnected_events > 0; }, 1000ms)) << "the server never ended";
        EXPECT_EQ(server.disconnect_reason, static_cast<int>(qb::io::async::event::disconnect_reason::buffer_overflow));
        EXPECT_EQ(server.pendingWrite(), 0u) << "something of the answer the cap refused stayed queued";
        EXPECT_EQ(server.writes, 0u) << "the dispatch that ended the server wrote: it had nothing to write";
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "the beginning of the answer the cap refused left";
    }
    qb::io::async::listener::current.clear();
}

// Two statements a server publishes while its queue cannot drain -- the server stopped: no write pass comes -- are two
// datagrams, in ONE iteration, never glued into one record (Huly QB-1284, every system). Under its former name the
// case published them in two iterations, the witness of an iteration's seal (red with no seal, "ab"); the boundary
// is the expression, and under that seal two statements of one iteration are ONE datagram -- "ab", red there, on
// Linux and on Windows. Held by the two seals of an expression, at its end and at the next one's
// beginning, which no one mutant removes (the mutant of each has a raw build for witness, in the shared body above).
// Renamed from AStoppedServersPublishesOfTwoIterationsAreTwoDatagrams.
TEST(UdpDatagramOwnErrors, AStoppedServersTwoPublishStatementsAreTwoDatagrams) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        pump_for(20ms);
        server.stop();
        server << std::string_view("a");
        server << std::string_view("b"); // the same iteration: no loop between them
        EXPECT_EQ(server.pendingWrite(), 2 * queued_size_of(1)) << "two statements went into one record";
        EXPECT_EQ(server.writes, 0u) << "a stopped server wrote";
        server.start();
        EXPECT_TRUE(pump_until([&] { return server.pendingWrite() == 0u || server.disconnected_events > 0; }));
        EXPECT_EQ(datagram_within(peer, 1000ms), "a");
        EXPECT_EQ(datagram_within(peer, 1000ms), "b");
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>");
        EXPECT_EQ(server.disconnected_events, 0u);
    }
    qb::io::async::listener::current.clear();
}

// A write-only object that is STOPPED writes nothing of what is published to it, and starts nothing: it leaves at its
// start() -- "nothing of a stopped object stays on its loop". After an `eos` its watcher watches
// nothing, started; stop() stops it, and `output<>::publish()` STARTED it again for writability: the datagram left
// while the object was stopped (red there, on Linux and on Windows; a mutant holds it). A server
// (`io<>`) keeps its watcher's mask and never starts it: the control leg, green there.
TEST(UdpDatagramOwnErrors, AStoppedWriteOnlyObjectWritesNothingOfWhatIsPublishedToItUntilItStarts) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.setDestination(loopback_of(peer));
        writer.start();
        ASSERT_TRUE(pump_until([&] { return !writer.is_writing(); }, 2000ms)) << "the writer watches writability with nothing queued";
        ASSERT_TRUE(writer.watching()) << "the writer's watcher is not started: the case proves nothing";
        writer.stop();
        const std::size_t writes = writer.writes;
        writer << std::string_view("held");
        EXPECT_FALSE(writer.watching()) << "a publish started the watcher of a stopped object";
        pump_for(100ms);
        EXPECT_EQ(writer.writes, writes) << "a stopped object wrote";
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "what was published to a stopped object left";
        EXPECT_EQ(writer.pendingWrite(), queued_size_of(4));
        writer.start();
        EXPECT_TRUE(pump_until([&] { return writer.pendingWrite() == 0u || writer.disconnected_events > 0; }));
        EXPECT_EQ(datagram_within(peer, 1000ms), "held") << "what was published to the stopped object, at its start()";
        EXPECT_EQ(writer.disconnected_events, 0u);

        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.setDestination(loopback_of(peer));
        server.start();
        pump_for(20ms);
        server.stop();
        server << std::string_view("kept");
        EXPECT_FALSE(server.watching()) << "a publish started the watcher of a stopped server";
        pump_for(100ms);
        EXPECT_EQ(server.writes, 0u) << "a stopped server wrote";
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>");
        server.start();
        EXPECT_TRUE(pump_until([&] { return server.pendingWrite() == 0u || server.disconnected_events > 0; }));
        EXPECT_EQ(datagram_within(peer, 1000ms), "kept");
    }
    qb::io::async::listener::current.clear();
}

// ---- one bad message never takes the messages of its iteration with it --------------------------------------------

// 700 statements of one iteration through a write-only object (red under an iteration's seal, on Linux and on Windows).
TEST(UdpDatagramOwnErrors, SevenHundredStatementsOfAWriteOnlyObjectAreSevenHundredDatagrams) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        seven_hundred_statements_are_seven_hundred_datagrams(writer, peer);
    }
    qb::io::async::listener::current.clear();
}

// The same through a server (red under an iteration's seal).
TEST(UdpDatagramOwnErrors, SevenHundredStatementsOfAServerAreSevenHundredDatagrams) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        seven_hundred_statements_are_seven_hundred_datagrams(server, peer);
    }
    qb::io::async::listener::current.clear();
}

// examples/02-io/04-udp.cpp's server: ONE request datagram holding two lines, the second's text too
// long for its answer ("Response to: ", 65 494 octets and the end: one octet past `MaxDatagramSize`), the two answers
// together past it too. The first answer leaves; nothing of the second (Huly QB-1284). An iteration's seal made the two
// answers one datagram -- no seal between two frames of one datagram --, and the second's text cut the FIRST answer
// too: nothing left (red there, on Linux and on Windows); unsealed, the first answer left glued to the second's prefix
// and end. One `event::eos`, the first answer's.
TEST(UdpDatagramOwnErrors, TheAnswerToALineLeavesWhenTheAnswerToTheNextIsTooLong) {
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    qb::io::udp::socket       asker;
    ASSERT_NO_FATAL_FAILURE(open_sender(asker, AF_INET));
    TextServer server;
    ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
    ASSERT_EQ(server.transport().set_buffer_size(1u << 20), 0);
    server.start();
    const auto        to      = qb::io::endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());
    const std::string text    = std::string(qb::io::udp::socket::MaxDatagramSize - 13u, 't'); // its answer: 65 508 octets
    const std::string request = "first\n" + text + "\n";
    ASSERT_LE(request.size(), qb::io::udp::socket::MaxDatagramSize);
    ASSERT_EQ(asker.write(request.data(), request.size(), to), static_cast<int>(request.size()));
    ASSERT_TRUE(pump_until([&] { return server.lines >= 2; })) << "the server never handled the two lines";
    EXPECT_TRUE(pump_until([&] { return server.pendingWrite() == 0u; }));
    std::vector<std::string> answers;
    char                     buffer[256];
    qb::io::endpoint         from;
    while (qb::io::socket::handle_read_ready(asker.native_handle(), answers.empty() ? 1000ms : 200ms) > 0) {
        const int got = asker.read(buffer, sizeof(buffer), from);
        if (got < 0)
            break;
        answers.emplace_back(buffer, static_cast<std::size_t>(got));
    }
    EXPECT_EQ(answers, std::vector<std::string>{"Response to: first\n"}) << "the first answer did not leave alone";
    EXPECT_EQ(server.eos_events, 1u) << "the eos of the first answer's datagram, and none for the cut";
}

// Two timers of one iteration, through a write-only object (red under an iteration's seal, on Linux and on Windows).
TEST(UdpDatagramOwnErrors, AWriteOnlyObjectsTwoTimersOfOneIterationPublishTwoDatagrams) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        two_timers_of_one_iteration_publish_two_datagrams(writer, peer);
    }
    qb::io::async::listener::current.clear();
}

// The same through a server (red under an iteration's seal).
TEST(UdpDatagramOwnErrors, AServersTwoTimersOfOneIterationPublishTwoDatagrams) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        two_timers_of_one_iteration_publish_two_datagrams(server, peer);
    }
    qb::io::async::listener::current.clear();
}

// An expression, or a named builder's scope, an exception unwinds leaves nothing: a server (red under iteration seals).
TEST(UdpDatagramOwnErrors, AServersExpressionThatUnwindsLeavesNothing) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        an_expression_that_unwinds_leaves_nothing<Server, qb::io::async::io<Server>>(server, peer);
    }
    qb::io::async::listener::current.clear();
}

// The same for a write-only object (red under an iteration's seal).
TEST(UdpDatagramOwnErrors, AWriteOnlyObjectsExpressionThatUnwindsLeavesNothing) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        an_expression_that_unwinds_leaves_nothing<OutputOnly, qb::io::async::output<OutputOnly>>(writer, peer);
    }
    qb::io::async::listener::current.clear();
}

// The limit `detail::datagram_builder` names: an operand whose EVALUATION publishes to the same object seals the
// expression's datagram there -- the inner expression's construction seals --, so `object << "a" << f()` with `f()`
// publishing "z" and returning "b" is three datagrams, "a", "z", "b": what follows such an operand is a datagram of its
// own (Huly QB-1284). An iteration's seal makes the three ONE datagram, "azb" (red there).
TEST(UdpDatagramOwnErrors, AnOperandThatPublishesToItsObjectSplitsTheExpressionThere) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        ASSERT_TRUE(pump_until([&] { return !writer.is_writing(); }, 2000ms)) << "the writer watches writability with nothing queued";
        const auto publishes_z = [&]() -> std::string_view {
            writer << std::string_view("z");
            return "b";
        };
        writer << std::string_view("a") << publishes_z();
        EXPECT_EQ(writer.pendingWrite(), 3 * queued_size_of(1)) << "an operand that published did not split its expression";
        drains_to(writer, peer, {"a", "z", "b"}, "an operand that publishes");
        EXPECT_EQ(writer.disconnected_events, 0u);
    }
    qb::io::async::listener::current.clear();
}

// Through a server: a chained operand is admitted as the first (red under an iteration's seal).
TEST(UdpDatagramOwnErrors, AServersChainedOperandIsAdmittedAsTheFirst) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        a_chained_operand_is_admitted_as_the_first<Server, qb::io::async::io<Server>>(server, peer);
    }
    qb::io::async::listener::current.clear();
}

// The same for a write-only object (red under an iteration's seal).
TEST(UdpDatagramOwnErrors, AWriteOnlyObjectsChainedOperandIsAdmittedAsTheFirst) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        a_chained_operand_is_admitted_as_the_first<OutputOnly, qb::io::async::output<OutputOnly>>(writer, peer);
    }
    qb::io::async::listener::current.clear();
}

// ---- an expression asks for what its builder took; every operand into its one datagram --------------------------

// An expression split at a co_await leaves what its builder took -- nothing stalls (red where the end asks for a
// queue larger than at its construction, on Linux and on Windows). A death test -- in a build without NDEBUG the
// builder's check stops the program at the resumed operand, the expression held across a pass of its loop; in a
// release build the statement runs here, and nothing stalls. The child re-executes the binary ("threadsafe"), as
// async-bases-framing's death tests do.
TEST(UdpDatagramOwnErrorsDeathTest, AWriteOnlyObjectsExpressionSplitAtACoAwaitLeavesWhatItTook) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
#ifndef NDEBUG
    qb::io::test::drain_log_writer_before_fork(); // a --gtest_repeat pass follows this binary's logging cases (Huly QB-1206)
#endif
    EXPECT_DEBUG_DEATH(on_a_write_only_object(an_expression_split_at_a_co_await_leaves_what_it_took), kHeldAcrossAPass);
}

// A const pipe first and second goes into the one datagram -- a server (red at the first where the free `<<` takes it).
TEST(UdpDatagramOwnErrors, AConstPipeOperandOfAServersExpressionGoesIntoItsOneDatagram) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        a_const_pipe_operand_goes_into_the_one_datagram(server, peer);
    }
    qb::io::async::listener::current.clear();
}

// The same for a write-only object (red at the first where the free `<<` takes it).
TEST(UdpDatagramOwnErrors, AConstPipeOperandOfAWriteOnlyObjectsExpressionGoesIntoItsOneDatagram) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        a_const_pipe_operand_goes_into_the_one_datagram(writer, peer);
    }
    qb::io::async::listener::current.clear();
}

// A non-const pipe and a pipe rvalue first, a pipe of each kind third, go into the one datagram -- a server and a
// write-only object (once ambiguous with the free `<<`, a non-const or rvalue first and a const third: red as a build).
TEST(UdpDatagramOwnErrors, APipeOperandOnceAmbiguousGoesIntoTheOneDatagram) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        a_pipe_operand_once_ambiguous_goes_into_the_one_datagram(server, peer);
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        a_pipe_operand_once_ambiguous_goes_into_the_one_datagram(writer, peer);
    }
    qb::io::async::listener::current.clear();
}

// An operand the admission refuses after its expression took one cuts what was taken -- a server (a mutant holds it).
TEST(UdpDatagramOwnErrors, AnOperandAServersAdmissionRefusesCutsWhatItsExpressionTook) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        an_operand_the_admission_refuses_cuts_what_its_expression_took(server, peer);
    }
    qb::io::async::listener::current.clear();
}

// The same for a write-only object (a mutant holds it).
TEST(UdpDatagramOwnErrors, AnOperandAWriteOnlyObjectsAdmissionRefusesCutsWhatItsExpressionTook) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        an_operand_the_admission_refuses_cuts_what_its_expression_took(writer, peer);
    }
    qb::io::async::listener::current.clear();
}

// An expression whose object begins to end after it took its operand asks nothing -- a server: a PIN of the rule.
// Asked writability there, it is red at the `is_writing()` assertions, but `io<>`'s writability modifies its watcher
// in place and drops no event fed to it: the server ends all the same, no defect there.
TEST(UdpDatagramOwnErrors, AServerThatBeginsToEndInAnExpressionIsAskedNothing) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        an_object_that_begins_to_end_in_an_expression_is_asked_nothing<Server, qb::io::async::io<Server>>(server, peer);
    }
    qb::io::async::listener::current.clear();
}

// The same for a write-only object (red where the end asks it writability).
TEST(UdpDatagramOwnErrors, AWriteOnlyObjectThatBeginsToEndInAnExpressionIsAskedNothing) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        an_object_that_begins_to_end_in_an_expression_is_asked_nothing<OutputOnly, qb::io::async::output<OutputOnly>>(writer, peer);
    }
    qb::io::async::listener::current.clear();
}

// A raw build that the beginning of an expression completes leaves, the expression refused -- a server (red where
// the end asks for a queue larger than at its construction; a mutant holds it).
TEST(UdpDatagramOwnErrors, ARawBuildTheBeginningOfAServersExpressionCompletesLeaves) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        a_raw_build_an_expression_completes_leaves(server, peer);
    }
    qb::io::async::listener::current.clear();
}

// The same for a write-only object (red where the end asks for a queue larger than at its construction; a mutant).
TEST(UdpDatagramOwnErrors, ARawBuildTheBeginningOfAWriteOnlyObjectsExpressionCompletesLeaves) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        a_raw_build_an_expression_completes_leaves(writer, peer);
    }
    qb::io::async::listener::current.clear();
}

// The head a split expression completed leaves, both expressions refused after it -- a server (a pin; a mutant
// holds it).
TEST(UdpDatagramOwnErrors, TheHeadASplitServersExpressionCompletedLeaves) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        the_head_a_split_expression_completed_leaves(server, peer);
    }
    qb::io::async::listener::current.clear();
}

// The same for a write-only object (a pin; a mutant holds it).
TEST(UdpDatagramOwnErrors, TheHeadASplitWriteOnlyObjectsExpressionCompletedLeaves) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        the_head_a_split_expression_completed_leaves(writer, peer);
    }
    qb::io::async::listener::current.clear();
}

// A datagram built in a destructor during an unwinding leaves whole -- a server (a pin; two mutants hold
// it).
TEST(UdpDatagramOwnErrors, AServersDatagramBuiltInADestructorDuringAnUnwindingLeavesWhole) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        a_datagram_built_in_a_destructor_during_an_unwinding_leaves_whole<Server, qb::io::async::io<Server>>(server, peer);
    }
    qb::io::async::listener::current.clear();
}

// The same for a write-only object (a pin; two mutants hold it).
TEST(UdpDatagramOwnErrors, AWriteOnlyObjectsDatagramBuiltInADestructorDuringAnUnwindingLeavesWhole) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        a_datagram_built_in_a_destructor_during_an_unwinding_leaves_whole<OutputOnly, qb::io::async::output<OutputOnly>>(writer, peer);
    }
    qb::io::async::listener::current.clear();
}

#endif // QB_DATAGRAM_CASES == 2

#if QB_DATAGRAM_CASES == 3 // datagram-loop

// ---- what a seal not the builder's own completed, the empty queue, publish_to(), the reply target; a debug
// ---- build's check of the co_await / nested-run rule ----------------------------------------------------------------

// Another coroutine's publish_to() in the suspension of an expression split at a co_await -- what the expression took
// before it leaves (red without `_kept`). A death test in a build without NDEBUG, as the case above.
TEST(UdpDatagramOwnErrorsDeathTest, AWriteOnlyObjectsExpressionSplitAtACoAwaitKeepsWhatAnotherSealCompleted) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
#ifndef NDEBUG
    qb::io::test::drain_log_writer_before_fork(); // a --gtest_repeat pass follows this binary's logging cases (Huly QB-1206)
#endif
    EXPECT_DEBUG_DEATH(on_a_write_only_object(an_expression_split_at_a_co_await_keeps_what_another_seal_completed), kHeldAcrossAPass);
}

// An operand that runs the loop -- a nested run() -- in a build without NDEBUG stops the program at the
// operand after it; in a release build an idle object's expression stays one datagram, and leaves.
TEST(UdpDatagramOwnErrorsDeathTest, AnOperandThatRunsTheLoopOfAWriteOnlyObjectIsHeldToItsExpression) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
#ifndef NDEBUG
    qb::io::test::drain_log_writer_before_fork(); // a --gtest_repeat pass follows this binary's logging cases (Huly QB-1206)
#endif
    EXPECT_DEBUG_DEATH(on_a_write_only_object(an_operand_that_runs_the_loop_in_an_expression), kHeldAcrossAPass);
}

// An expression held across a pass that ends by unwinding is cut, and the check stops nothing there -- in
// every build (a mutant checking that end too stops the program in a build without NDEBUG).
TEST(UdpDatagramOwnErrors, AWriteOnlyObjectsExpressionUnwoundAfterAPassIsCut) {
    on_a_write_only_object(an_expression_unwound_after_a_pass_is_cut);
}

// Forty expressions from one call site, each in a pass of its own, are each checked against the pass it
// began in -- the table of passes, kept outside the builder, cleared by each end; a pin in every build (the
// construction drops its own address's entries, and an end that forgets nothing is the death test's below to tell).
TEST(UdpDatagramOwnErrors, AWriteOnlyObjectsExpressionsInPassesOfTheirOwnAreEachHeldToItsOwn) {
    on_a_write_only_object(expressions_in_passes_of_their_own_are_held_to_their_own);
}

// Builders that end out of order -- the table's out-of-order removal, which no expression makes -- are each
// held to their own pass; a pin in every build.
TEST(UdpDatagramOwnErrors, AWriteOnlyObjectsBuildersThatEndOutOfOrderAreEachHeldToTheirOwn) {
    on_a_write_only_object(builders_that_end_out_of_order_are_each_held_to_their_own);
}

// A builder held across a pass after an earlier one ended out of order is still held to its own pass -- in
// a build without NDEBUG the program stops (a mutant: the removal that moves nothing loses its entry).
TEST(UdpDatagramOwnErrorsDeathTest, AWriteOnlyObjectsBuilderAnEarlierOneEndedUnderIsHeldToItsExpression) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
#ifndef NDEBUG
    qb::io::test::drain_log_writer_before_fork(); // a --gtest_repeat pass follows this binary's logging cases (Huly QB-1206)
#endif
    EXPECT_DEBUG_DEATH(on_a_write_only_object(a_builder_an_earlier_one_ended_under_is_held_to_its_expression), kHeldAcrossAPass);
}

// Each end forgets its pass -- a builder held across a pass after sixteen others ended, each at an
// address of its own, is still held to its expression: in a build without NDEBUG the program stops (a mutant: ends
// that forget nothing fill the table with addresses no construction drops, and the seventeenth builder is not checked).
TEST(UdpDatagramOwnErrorsDeathTest, AWriteOnlyObjectsBuilderHeldAcrossAPassAfterSixteenEndedIsHeldToItsExpression) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
#ifndef NDEBUG
    qb::io::test::drain_log_writer_before_fork(); // a --gtest_repeat pass follows this binary's logging cases (Huly QB-1206)
#endif
    EXPECT_DEBUG_DEATH(on_a_write_only_object(a_builder_held_across_a_pass_after_sixteen_ended_is_held_to_its_expression), kHeldAcrossAPass);
}

// What a seal not the expression's own completed leaves, whatever the expression does after it -- a server
// (red without `_kept`, each shape on a server of its own: a stalled one would hold the next shape's datagrams).
TEST(UdpDatagramOwnErrors, WhatASealNotItsExpressionsCompletedLeavesAServer) {
    for (const auto how : {foreign_seal::publish_to, foreign_seal::destination, foreign_seal::then_a_throw, foreign_seal::then_a_raw_build}) {
        SCOPED_TRACE(::testing::Message() << "shape " << static_cast<int>(how));
        qb::io::async::init();
        {
            qb::io::transport::udp peer, other;
            ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
            ASSERT_NO_FATAL_FAILURE(open_receiver(other));
            Server server;
            ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
            server.start();
            server.setDestination(loopback_of(peer));
            what_a_seal_not_its_own_completed_leaves(server, peer, other, how);
        }
        qb::io::async::listener::current.clear();
    }
}

// The same for a write-only object (red without `_kept`).
TEST(UdpDatagramOwnErrors, WhatASealNotItsExpressionsCompletedLeavesAWriteOnlyObject) {
    for (const auto how : {foreign_seal::publish_to, foreign_seal::destination, foreign_seal::then_a_throw, foreign_seal::then_a_raw_build}) {
        SCOPED_TRACE(::testing::Message() << "shape " << static_cast<int>(how));
        qb::io::async::init();
        {
            qb::io::transport::udp peer, other;
            ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
            ASSERT_NO_FATAL_FAILURE(open_receiver(other));
            OutputOnly writer;
            ASSERT_TRUE(writer.transport().init());
            writer.start();
            writer.setDestination(loopback_of(peer));
            what_a_seal_not_its_own_completed_leaves(writer, peer, other, how);
        }
        qb::io::async::listener::current.clear();
    }
}

// An end never asks for an empty queue -- a server (red where it does; a mutant holds it).
TEST(UdpDatagramOwnErrors, AServersEndNeverAsksForAnEmptyQueue) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        an_end_never_asks_for_an_empty_queue<Server, qb::io::async::io<Server>>(server, peer);
    }
    qb::io::async::listener::current.clear();
}

// The same for a write-only object (red where it does; a mutant holds it).
TEST(UdpDatagramOwnErrors, AWriteOnlyObjectsEndNeverAsksForAnEmptyQueue) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        an_end_never_asks_for_an_empty_queue<OutputOnly, qb::io::async::output<OutputOnly>>(writer, peer);
    }
    qb::io::async::listener::current.clear();
}

// The texts' rule: publish_to() asks nothing of a server's loop outside a read -- a pin, green before QB-1284 too
// (five mutants hold it).
TEST(UdpDatagramOwnErrors, PublishToAsksNothingOfAServersLoop) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        publish_to_asks_nothing_of_the_loop<Server, qb::io::async::io<Server>>(server, peer);
    }
    qb::io::async::listener::current.clear();
}

// The same for a write-only object.
TEST(UdpDatagramOwnErrors, PublishToAsksNothingOfAWriteOnlyObjectsLoop) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        publish_to_asks_nothing_of_the_loop<OutputOnly, qb::io::async::output<OutputOnly>>(writer, peer);
    }
    qb::io::async::listener::current.clear();
}

// ---- every datagram a handler queued leaves; a raw build something else sealed; the table of passes of a
// ---- program that mixes NDEBUG -------------------------------------------------------------------------------------

// Every datagram a server's handler queues leaves, however it queued them -- `publish(data, size)` three times,
// `publish_to()` to two peers, a raw build and a `publish(data, size)` -- over the IPv4 loopback (red before
// QB-1284, at the second datagram; a mutant holds it). Each shape on a server of its own: a stalled one
// would hold the next shape's datagrams.
TEST(UdpDatagramOwnErrors, EveryDatagramAServersHandlerQueuesLeaves) {
    struct shape {
        std::string_view         request;
        std::vector<std::string> to_peer, to_other;
    };
    const std::vector<shape> shapes{{"three", {"one", "two", "six"}, {}}, {"notify", {"ack"}, {"note"}}, {"raw-then", {"raw", "two"}, {}}};
    for (auto const &how : shapes) {
        SCOPED_TRACE(::testing::Message() << "a handler that answers \"" << how.request << "\"");
        qb::io::async::init();
        {
            qb::io::transport::udp peer, other;
            ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
            ASSERT_NO_FATAL_FAILURE(open_receiver(other));
            Server server;
            ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
            server.start();
            every_datagram_a_handler_queued_leaves(server, peer, other, how.request, how.to_peer, how.to_other);
        }
        qb::io::async::listener::current.clear();
    }
}

// A server that ends between its handler and the write half of its dispatch -- that half, its last pass, writes
// everything its handler queued (red before: the first datagram alone; a mutant holds it).
TEST(UdpDatagramOwnErrors, AServerEndedBeforeItsWriteHalfWritesWhatItsHandlerQueued) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        LeavesAtTheReadsEnd server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        an_object_ended_before_its_write_half_writes_what_its_handler_queued(server, peer);
    }
    qb::io::async::listener::current.clear();
}

// ---- the pace of a datagram object: its queue, its bursts, its reads under a refusal, its end -----------------------

namespace datagram_own_errors_test {

/// Every datagram `s`, not blocking, holds now is read and dropped: how many.
inline std::size_t
take_all(qb::io::udp::socket &s) {
    std::size_t      taken = 0;
    char             buffer[64];
    qb::io::endpoint from;
    while (s.read(buffer, sizeof(buffer), from) >= 0)
        ++taken;
    return taken;
}

/// The PACE of a datagram object (Huly QB-1284). `server` -- started, its `per_request`, `how` and `several` set --
/// is sent `requests` requests by `client`, ONE ALWAYS WAITING on its socket when the loop runs (the next is sent
/// before the pass, and the socket read readable), and `client` and `other` read everything they are sent: a socket
/// that takes every send. The longest queue a handler leaves is what ONE request queues, whatever the number of
/// requests. A write pass wrote one datagram to an IP destination: with two a request the queue grew by one a
/// request -- red there before the fix, the queue of the last request `requests` datagrams long, and for every `how`
/// (3.3.0: for `publish_to()`, its statements being one datagram). Past `datagrams_a_pass` a request, what a pass
/// leaves is written before the next read. `exact`: a family whose sends are never refused (IP) -- every datagram
/// is written once and received.
inline void
a_queue_stays_under_what_one_request_queues(Paced &server, qb::io::udp::socket &client, qb::io::udp::socket &other,
                                            qb::io::endpoint const &server_at, std::size_t const requests, bool const exact) {
    const std::size_t one = queued_size_of(3), per_request = server.per_request;
    ASSERT_NE(one, 0u);
    ASSERT_EQ(client.set_nonblocking(true), 0);
    ASSERT_EQ(other.set_nonblocking(true), 0);
    const int   fd   = server.transport().native_handle();
    std::size_t sent = 0, got = 0;
    // A pass reads one request and writes `datagrams_a_pass` datagrams at most: the passes all the requests take, and
    // as many again for a host that reports a datagram late.
    const std::size_t passes = 2 * requests * (2 + per_request / static_cast<std::size_t>(qb::io::async::detail::datagrams_a_pass)) + 64;
    std::size_t       pass   = 0;
    for (; pass < passes && (server.received < requests || server.pendingWrite() != 0) && server.disconnected_events == 0; ++pass) {
        if (sent < requests && sent == server.received) {
            ASSERT_EQ(client.write("ask", 3, server_at), 3) << "request " << sent;
            ++sent;
        }
        if (sent > server.received) {
            ASSERT_GT(qb::io::socket::handle_read_ready(fd, 5000ms), 0) << "request " << sent << " never reached the server's socket";
        }
        qb::io::async::run(EVRUN_NOWAIT);
        got += take_all(client) + take_all(other);
    }
    EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    ASSERT_EQ(server.received, requests) << "after " << pass << " passes";
    EXPECT_EQ(server.pendingWrite(), 0u) << "after " << pass << " passes";
    EXPECT_LE(server.peak, per_request * one) << "the queue grew with the requests: " << server.peak / one << " datagrams queued at most, "
                                              << per_request << " a request, " << requests << " requests";
    EXPECT_GE(server.peak, one) << "the handler queued nothing: the case proves nothing";
    if (exact) {
        EXPECT_EQ(server.writes, requests * per_request) << "one write a datagram queued";
        EXPECT_EQ(server.dropped_writes(), 0u);
        for (int more = 0; more < 2000 && got < requests * per_request; ++more) {
            if (qb::io::socket::handle_read_ready(client.native_handle(), 1ms) > 0
                || qb::io::socket::handle_read_ready(other.native_handle(), 1ms) > 0)
                got += take_all(client) + take_all(other);
        }
        EXPECT_EQ(got, requests * per_request) << "a datagram the server wrote never arrived";
    } else
        EXPECT_GE(server.writes + server.dropped_writes(), requests * per_request);
}

/// The requests a pace case sends a server that queues `per_request` datagrams a request: enough for a queue that
/// grows with them to pass what one request queues several times over.
[[nodiscard]] constexpr std::size_t
requests_for(std::size_t const per_request) {
    return per_request >= 1000u ? 4u : per_request >= 64u ? 8u : 48u;
}

/// `a_queue_stays_under_what_one_request_queues()` over the loopback of `af` (AF_INET, AF_INET6), for every way a
/// handler queues, to one destination and to two, and from one datagram a request to a thousand: under the budget of
/// a pass, at it, one past it and far past it.
inline void
the_pace_over_the_loopback_of(int const af) {
    const char *const loopback = af == AF_INET6 ? "::1" : "127.0.0.1";
    for (const queued how : {queued::statements, queued::publish, queued::publish_to, queued::raw}) {
        for (const bool several : {false, true}) {
            if (how == queued::raw && !several)
                continue; // raw builds to one destination are ONE datagram: nothing seals them apart
            for (const std::size_t per_request : {1u, 2u, 5u, 64u, 65u, 100u, 1000u}) {
                SCOPED_TRACE(::testing::Message()
                             << "queued by " << static_cast<int>(how) << (several ? ", two destinations, " : ", one destination, ")
                             << per_request << " datagrams a request");
                qb::io::async::init();
                {
                    qb::io::udp::socket client, other;
                    ASSERT_NO_FATAL_FAILURE(open_sender(client, af));
                    ASSERT_NO_FATAL_FAILURE(open_sender(other, af));
                    Paced server;
                    ASSERT_EQ(af == AF_INET6 ? server.transport().bind_v6(0, loopback) : server.transport().bind_v4(0, loopback), 0);
                    server.per_request = per_request;
                    server.how         = how;
                    server.several     = several;
                    server.other       = qb::io::endpoint().as_in(loopback, other.local_endpoint().port());
                    server.start();
                    const auto server_at = qb::io::endpoint().as_in(loopback, server.transport().local_endpoint().port());
                    a_queue_stays_under_what_one_request_queues(server, client, other, server_at, requests_for(per_request), true);
                }
                qb::io::async::listener::current.clear();
            }
        }
    }
}

/// What `peer` holds once `expected` datagrams have reached it, or the wait is over: how many.
inline std::size_t
received_of(qb::io::udp::socket &peer, std::size_t const expected) {
    std::size_t got = take_all(peer);
    for (int more = 0; more < 2000 && got < expected; ++more) {
        if (qb::io::socket::handle_read_ready(peer.native_handle(), 1ms) > 0)
            got += take_all(peer);
    }
    return got;
}

/// A stock UDP server that writes what a pass left ITSELF, in `on(event::pending_write)` -- 3.3.0's own loop, `while
/// (pendingWrite()) write();` --, and counts what it is handed.
class WritesWhatAPassLeft : public qb::io::async::udp::server<WritesWhatAPassLeft> {
public:
    using Protocol = WholeDatagram<WritesWhatAPassLeft>;

    std::size_t received       = 0;
    std::size_t pending_writes = 0;
    std::size_t eos_events     = 0;

    void
    on(Protocol::message &&) {
        ++received;
    }
    void
    on(qb::io::async::event::pending_write &&) {
        ++pending_writes;
        while (this->pendingWrite() != 0) {
            if (this->write() < 0)
                break;
        }
    }
    void
    on(qb::io::async::event::eos &&) {
        ++eos_events;
    }
};

} // namespace datagram_own_errors_test

// The queue of a server that answers every request with N datagrams stays under what ONE request queues, a request
// always waiting on its socket: over the IPv4 loopback, every way a handler queues, one destination and two, N from
// 1 to 1000 (red before from N = 2: the queue grew by N - 1 datagrams a request; N = 1 is the control).
TEST(UdpDatagramOwnErrors, AQueueStaysUnderWhatOneRequestQueuesOverIpv4) {
    the_pace_over_the_loopback_of(AF_INET);
}

// The same over the IPv6 loopback.
TEST(UdpDatagramOwnErrors, AQueueStaysUnderWhatOneRequestQueuesOverIpv6) {
    if (!ipv6_loopback_available())
        GTEST_SKIP() << "no IPv6 loopback on this host";
    the_pace_over_the_loopback_of(AF_INET6);
}

#if !defined(_WIN32) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// The same over AF_UNIX, each answer named to its destination: its pass was written on already, 64 datagrams at
// most, and read again at once -- past 64 a request the queue grew as an IP object's (red before from N = 65). A
// peer's queue is short and what it has no room for is dropped and counted, as a network drops it: the queue is what
// the case reads, not what arrived.
TEST(UdpDatagramOwnErrors, AQueueStaysUnderWhatOneRequestQueuesOverAfUnix) {
    for (const queued how : {queued::statements, queued::publish, queued::publish_to, queued::raw}) {
        for (const bool several : {false, true}) {
            if (how == queued::raw && !several)
                continue;
            for (const std::size_t per_request : {1u, 2u, 5u, 64u, 65u, 100u, 1000u}) {
                SCOPED_TRACE(::testing::Message()
                             << "queued by " << static_cast<int>(how) << (several ? ", two destinations, " : ", one destination, ")
                             << per_request << " datagrams a request");
                unix_path server_path{"pace-srv"}, client_path{"pace-cli"}, other_path{"pace-oth"};
                qb::io::async::init();
                {
                    qb::io::udp::socket client, other;
                    ASSERT_EQ(client.bind_un(client_path.path), 0);
                    ASSERT_EQ(other.bind_un(other_path.path), 0);
                    Paced server;
                    ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
                    server.per_request = per_request;
                    server.how         = how;
                    server.several     = several;
                    server.other       = other_path.endpoint();
                    server.start();
                    a_queue_stays_under_what_one_request_queues(server, client, other, server_path.endpoint(), requests_for(per_request),
                                                                false);
                }
                qb::io::async::listener::current.clear();
            }
        }
    }
}
#endif

// Between two bursts of a datagram object the loop's other watchers are served: a thousand datagrams queued by one
// handler leave `datagrams_a_pass` a pass, a second watcher of the loop served between two passes, and the object
// does not read meanwhile -- what a pass leaves on its budget is written before the next read (held by two mutants:
// a pass with no budget; a pass that leaves readability watched).
TEST(UdpDatagramOwnErrors, TheLoopsOtherWatchersAreServedBetweenTwoBurstsOfADatagramObject) {
    constexpr std::size_t budget = static_cast<std::size_t>(qb::io::async::detail::datagrams_a_pass), queued_datagrams = 1000;
    qb::io::async::init();
    {
        qb::io::udp::socket client, other;
        ASSERT_NO_FATAL_FAILURE(open_sender(client, AF_INET));
        ASSERT_NO_FATAL_FAILURE(open_sender(other, AF_INET));
        ASSERT_EQ(client.set_nonblocking(true), 0);
        Paced server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.per_request = queued_datagrams;
        server.start();
        const auto server_at = qb::io::endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());
        ASSERT_EQ(client.write("ask", 3, server_at), 3);
        ASSERT_GT(qb::io::socket::handle_read_ready(server.transport().native_handle(), 5000ms), 0);
        counts_its_turns second{server};
        std::size_t      got = 0;
        qb::io::async::run(EVRUN_NOWAIT);
        ASSERT_EQ(server.received, 1u) << "the first pass did not hand the request over";
        EXPECT_EQ(server.writes, budget) << "the pass that handed the request over did not write its budget";
        EXPECT_TRUE(server.is_writing()) << "nothing watches for what the pass left";
        EXPECT_FALSE(server.is_reading()) << "the object reads again with more than a pass's budget queued";
        // A second request waits from here on: it is read once the first one's answers have left, never before.
        ASSERT_EQ(client.write("ask", 3, server_at), 3);
        ASSERT_GT(qb::io::socket::handle_read_ready(server.transport().native_handle(), 5000ms), 0);
        for (int pass = 0; pass < 200 && server.received < 2; ++pass) {
            got += take_all(client);
            qb::io::async::run(EVRUN_NOWAIT);
            if (server.received < 2) {
                EXPECT_LE(server.writes, queued_datagrams) << "a datagram was written twice";
            } else
                EXPECT_EQ(server.writes, queued_datagrams + budget) << "the second request was read before the first one's answers had left";
        }
        ASSERT_EQ(server.received, 2u);
        for (int pass = 0; pass < 200 && server.pendingWrite() != 0; ++pass) {
            got += take_all(client);
            qb::io::async::run(EVRUN_NOWAIT);
        }
        EXPECT_EQ(server.pendingWrite(), 0u);
        EXPECT_EQ(server.writes, 2 * queued_datagrams);
        EXPECT_LE(second.most_between_two, budget) << "a burst passed the budget of a pass with the second watcher unserved";
        EXPECT_GE(second.turns, 2 * (queued_datagrams / budget)) << "the second watcher was not served between the passes";
        EXPECT_TRUE(server.is_reading()) << "the drain did not watch readability again";
        EXPECT_FALSE(server.is_writing()) << "the drain left writability watched";
        got += received_of(client, 2 * queued_datagrams - got);
        EXPECT_EQ(got, 2 * queued_datagrams) << "a datagram the server wrote never arrived";
        EXPECT_EQ(server.dropped_writes(), 0u);
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();
}

#if defined(__linux__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
/// A dozen AF_UNIX sockets that read nothing, a datagram each in turn: none is past the ten datagrams a socket queues
/// where net.unix.max_dgram_qlen is the kernel's default.
struct a_dozen_that_read_nothing {
    std::vector<std::unique_ptr<unix_path>>           paths;
    std::vector<std::unique_ptr<qb::io::udp::socket>> sockets;

    void
    open() {
        for (int i = 0; i < 12; ++i) {
            paths.push_back(std::make_unique<unix_path>("dozen-" + std::to_string(i)));
            sockets.push_back(std::make_unique<qb::io::udp::socket>());
            ASSERT_EQ(sockets.back()->bind_un(paths.back()->path), 0) << "errno " << errno;
        }
    }
    void
    queue_at(Paced &object, std::size_t datagrams, std::string const &payload) {
        for (std::size_t i = 0; i < datagrams; ++i)
            ASSERT_NE(object.publish_to(paths[_next++ % paths.size()]->endpoint(), payload.data(), payload.size()), nullptr);
    }

private:
    std::size_t _next = 0;
};

// A head kept for the object's own full buffer is written again once that buffer has room, never before: its later
// tries ask first. That holds after a pass which ended on its budget and held the object's reads too: the request that
// gave the reads back holds none for the tries that follow (held by a mutant: the fire that leaves what gave the reads
// back in the request feeds a write at every try, nine in 400 ms, each refused).
TEST(UdpDatagramOwnErrors, AHeadKeptAfterAPassThatHeldTheReadsIsNotWrittenWhileItsBufferIsFull) {
    constexpr std::size_t budget = static_cast<std::size_t>(qb::io::async::detail::datagrams_a_pass);
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        a_dozen_that_read_nothing peers;
        ASSERT_NO_FATAL_FAILURE(peers.open());
        unix_path own{"dozen-own"};
        Paced     object;
        ASSERT_EQ(object.transport().bind_un(own.path), 0);
        const int fd = object.transport().native_handle(), asked = 100'000;
        ASSERT_EQ(::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &asked, sizeof(asked)), 0) << "errno " << errno;
        object.start();
        ASSERT_NO_FATAL_FAILURE(peers.queue_at(object, budget, "s"));
        ASSERT_NO_FATAL_FAILURE(peers.queue_at(object, 48, std::string(8000, 'b'))); // more than the buffer holds
        object.ready_to_write();
        for (int pass = 0; pass < 50 && object.writes == 0; ++pass)
            qb::io::async::run(EVRUN_NOWAIT);
        ASSERT_EQ(object.writes, budget) << "the first pass did not end on its budget";
        ASSERT_FALSE(object.is_reading()) << "the first pass did not hold the reads: the case proves nothing";
        ASSERT_TRUE(pump_until([&] { return object.is_reading() && charged_to(fd) >= send_buffer_of(fd); }, 2000ms))
            << "the object's buffer never filled: charged " << charged_to(fd) << " of " << send_buffer_of(fd);
        pump_for(5ms);
        const std::size_t writes = object.writes;
        pump_for(400ms);
        EXPECT_LE(object.writes - writes, 1u) << "the kept head was written into a buffer that has no room";
        EXPECT_GT(object.pendingWrite(), 0u);
        EXPECT_TRUE(object.is_reading()) << "the object does not read while its buffer is full";
        EXPECT_EQ(object.dropped_writes(), 0u);
        EXPECT_EQ(object.disconnected_events, 0u);
    }
}

// The request of a write pass cannot be made -- no memory for it --: nothing is suspended for it. A pass that ends on
// its budget leaves the reads watched beside the writability, as in 3.3.0; the object reads its peer, and its queue
// leaves (held by a mutant: the reads held for a pass that was never asked, the object deaf and its queue stuck).
TEST(UdpDatagramOwnErrors, AnObjectWhoseWritePassCannotBeAskedForReadsOnAndDrains) {
    if (!qb::test::global_allocation::replaced)
        GTEST_SKIP() << "the sanitizer's runtime defines the allocation functions: none can be refused";
    constexpr std::size_t budget = static_cast<std::size_t>(qb::io::async::detail::datagrams_a_pass);
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        a_dozen_that_read_nothing peers;
        ASSERT_NO_FATAL_FAILURE(peers.open());
        unix_path own{"dozen-own"};
        Paced     object;
        ASSERT_EQ(object.transport().bind_un(own.path), 0);
        object.start();
        ASSERT_NO_FATAL_FAILURE(peers.queue_at(object, 100, "s"));
        refused_allocations = 0;
        refuses_allocations = true;
        object.ready_to_write();
        for (int pass = 0; pass < 50 && object.writes == 0; ++pass)
            qb::io::async::run(EVRUN_NOWAIT);
        refuses_allocations = false;
        ASSERT_GT(refused_allocations, 0u) << "the pass asked for no memory: the case proves nothing";
        ASSERT_EQ(object.writes, budget) << "the first pass did not end on its budget";
        EXPECT_TRUE(object.is_reading()) << "the reads are held for a pass that was not asked";
        ASSERT_EQ(peers.sockets[0]->write("ask", 3, own.endpoint()), 3) << "errno " << errno;
        EXPECT_TRUE(pump_until([&] { return object.received == 1u && object.pendingWrite() == 0u; }, 2000ms))
            << "received " << object.received << ", still queued " << object.pendingWrite();
        EXPECT_EQ(object.dropped_writes(), 0u);
        EXPECT_EQ(object.disconnected_events, 0u);
    }
}
#endif

// A write that cannot be made never suspends the reads: with more than a pass's budget queued the object writes
// before it reads again, and a socket that then refuses -- a would-block, the head kept -- has readability watched
// again: the request that waited is handed over with nothing written meanwhile (red before at the first test, an
// object that read with a hundred datagrams queued; held by a mutant: the refusal leaves the watch as it was, and the
// object is deaf for as long as its socket refuses).
TEST(UdpDatagramOwnErrors, ADatagramObjectWhoseSocketRefusesGoesOnReading) {
    constexpr std::size_t budget = static_cast<std::size_t>(qb::io::async::detail::datagrams_a_pass), per_request = 100;
    qb::io::async::init();
    {
        qb::io::udp::socket client, other;
        ASSERT_NO_FATAL_FAILURE(open_sender(client, AF_INET));
        ASSERT_NO_FATAL_FAILURE(open_sender(other, AF_INET));
        ASSERT_EQ(client.set_nonblocking(true), 0);
        Paced server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.per_request = per_request;
        server.start();
        const auto        server_at = qb::io::endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());
        const std::size_t one       = queued_size_of(3);
        ASSERT_EQ(client.write("ask", 3, server_at), 3);
        ASSERT_GT(qb::io::socket::handle_read_ready(server.transport().native_handle(), 5000ms), 0);
        qb::io::async::run(EVRUN_NOWAIT);
        ASSERT_EQ(server.received, 1u);
        ASSERT_EQ(server.writes, budget);
        ASSERT_FALSE(server.is_reading()) << "the object reads again with more than a pass's budget queued: the case proves nothing";

        server.refuse = 1000; // the socket takes nothing from here on
        ASSERT_EQ(client.write("ask", 3, server_at), 3);
        ASSERT_GT(qb::io::socket::handle_read_ready(server.transport().native_handle(), 5000ms), 0);
        for (int pass = 0; pass < 20 && server.received < 2; ++pass)
            qb::io::async::run(EVRUN_NOWAIT);
        EXPECT_EQ(server.received, 2u) << "the object is deaf while its socket refuses";
        EXPECT_GT(server.refused, 0u) << "no write was refused: the case proves nothing";
        EXPECT_EQ(server.writes, budget) << "a datagram left while the socket refused";
        EXPECT_EQ(server.pendingWrite(), (2 * per_request - budget) * one) << "a refused head was dropped, or written twice";
        EXPECT_TRUE(server.is_reading());
        EXPECT_TRUE(server.is_writing()) << "nothing watches for the head the socket refused";

        server.refuse   = 0; // and takes every send again
        std::size_t got = 0;
        for (int pass = 0; pass < 200 && server.pendingWrite() != 0; ++pass) {
            got += take_all(client);
            qb::io::async::run(EVRUN_NOWAIT);
        }
        EXPECT_EQ(server.pendingWrite(), 0u);
        EXPECT_EQ(server.writes, 2 * per_request) << "one write a datagram queued, refusals apart";
        EXPECT_TRUE(server.is_reading());
        EXPECT_FALSE(server.is_writing());
        got += received_of(client, 2 * per_request - got);
        EXPECT_EQ(got, 2 * per_request);
        EXPECT_EQ(server.dropped_writes(), 0u);
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();
}

// The same for a `write()` that takes NOTHING and reports no refusal -- one of an application's, which answers 0 and
// leaves the queue as it stood: a queue no budget left, so nothing waits behind it. With more than a budget queued the
// object writes before it reads; when its `write()` then takes nothing it reads again -- the request that waited is
// handed over --, and writability stays watched, as before: that `write()` is called at each one. A pass calls it
// once, as 3.3.0's did, never a budget of times. (Red before: the object stayed on writability alone, deaf for as
// long as its `write()` took nothing, calling it sixty-four times a pass; before the pace, a pass called it once and
// the object read. Held by a mutant: the pass that met it is read as one that ended on its budget.)
TEST(UdpDatagramOwnErrors, ADatagramObjectWhoseOwnWriteTakesNothingGoesOnReading) {
    constexpr std::size_t budget = static_cast<std::size_t>(qb::io::async::detail::datagrams_a_pass), per_request = 100;
    qb::io::async::init();
    {
        qb::io::udp::socket client, other;
        ASSERT_NO_FATAL_FAILURE(open_sender(client, AF_INET));
        ASSERT_NO_FATAL_FAILURE(open_sender(other, AF_INET));
        ASSERT_EQ(client.set_nonblocking(true), 0);
        Paced server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.per_request = per_request;
        server.start();
        const auto        server_at = qb::io::endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());
        const std::size_t one       = queued_size_of(3);
        ASSERT_EQ(client.write("ask", 3, server_at), 3);
        ASSERT_GT(qb::io::socket::handle_read_ready(server.transport().native_handle(), 5000ms), 0);
        qb::io::async::run(EVRUN_NOWAIT);
        ASSERT_EQ(server.received, 1u);
        ASSERT_EQ(server.writes, budget);
        ASSERT_FALSE(server.is_reading()) << "the object reads again with more than a pass's budget queued: the case proves nothing";

        server.idle = true; // its write() takes nothing from here on, and says no refusal
        ASSERT_EQ(client.write("ask", 3, server_at), 3);
        ASSERT_GT(qb::io::socket::handle_read_ready(server.transport().native_handle(), 5000ms), 0);
        std::size_t passes = 0;
        for (; passes < 20 && server.received < 2; ++passes)
            qb::io::async::run(EVRUN_NOWAIT);
        EXPECT_EQ(server.received, 2u) << "the object is deaf while its write() takes nothing";
        EXPECT_GT(server.idled, 0u) << "no write took nothing: the case proves nothing";
        EXPECT_LE(server.idled, passes) << "a pass called a write() that takes nothing more than once";
        EXPECT_EQ(server.writes, budget) << "a datagram left while write() took nothing";
        EXPECT_EQ(server.pendingWrite(), (2 * per_request - budget) * one);
        EXPECT_TRUE(server.is_reading());
        EXPECT_TRUE(server.is_writing()) << "nothing asks for the write() that took nothing";
        EXPECT_EQ(server.disconnected_events, 0u);

        server.idle     = false; // and writes again
        std::size_t got = 0;
        for (int pass = 0; pass < 200 && server.pendingWrite() != 0; ++pass) {
            got += take_all(client);
            qb::io::async::run(EVRUN_NOWAIT);
        }
        EXPECT_EQ(server.pendingWrite(), 0u);
        EXPECT_EQ(server.writes, 2 * per_request) << "one write a datagram queued";
        EXPECT_TRUE(server.is_reading());
        EXPECT_FALSE(server.is_writing());
        got += received_of(client, 2 * per_request - got);
        EXPECT_EQ(got, 2 * per_request);
        EXPECT_EQ(server.dropped_writes(), 0u);
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();

    // Met in the write half of a dispatch, for datagrams that asked nothing of the loop (`publish_to()`): nothing
    // watched writability for them, and the pass that met the `write()` taking nothing does, as the pass of one
    // write did before the pace -- or they waited for the object's next read. (Held by a mutant: it watches nothing.)
    qb::io::async::init();
    {
        qb::io::udp::socket client;
        ASSERT_NO_FATAL_FAILURE(open_sender(client, AF_INET));
        ASSERT_EQ(client.set_nonblocking(true), 0);
        Paced server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.per_request = 3;
        server.how         = queued::publish_to;
        server.idle        = true;
        server.start();
        const auto server_at = qb::io::endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());
        ASSERT_EQ(client.write("ask", 3, server_at), 3);
        ASSERT_GT(qb::io::socket::handle_read_ready(server.transport().native_handle(), 5000ms), 0);
        qb::io::async::run(EVRUN_NOWAIT);
        ASSERT_EQ(server.received, 1u);
        EXPECT_EQ(server.idled, 1u) << "the write half of a dispatch calls a write() that takes nothing once";
        EXPECT_EQ(server.writes, 0u);
        EXPECT_EQ(server.pendingWrite(), 3 * queued_size_of(3));
        EXPECT_TRUE(server.is_reading());
        EXPECT_TRUE(server.is_writing()) << "nothing asks for what publish_to() queued once write() took nothing";

        server.idle     = false;
        std::size_t got = 0;
        for (int pass = 0; pass < 200 && server.pendingWrite() != 0; ++pass) {
            got += take_all(client);
            qb::io::async::run(EVRUN_NOWAIT);
        }
        EXPECT_EQ(server.pendingWrite(), 0u) << "what publish_to() queued waits for the object's next read";
        EXPECT_EQ(server.writes, 3u);
        EXPECT_FALSE(server.is_writing());
        got += received_of(client, 3 - got);
        EXPECT_EQ(got, 3u);
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();
}

// A `write()` that takes nothing FROM ITS FIRST CALL, on an object that is not ending and whose queue no budget
// left: one statement a request, the output held (a pause of the component's own, a pace it keeps). The object reads
// every request that waits, its `write()` is called ONCE a pass as 3.3.0 called it -- the queue's length read before
// the write tells a call that took nothing from one that sent an empty datagram, with no second call --, and what was
// held leaves once it writes again. (Red before: two calls a pass; the review's program, on the pace alone: one
// request read of four, and sixty-four calls a pass.)
TEST(UdpDatagramOwnErrors, AnObjectWhoseWriteTakesNothingFromItsFirstCallReadsOnAndIsCalledOnceAPass) {
    qb::io::async::init();
    {
        qb::io::udp::socket client;
        ASSERT_NO_FATAL_FAILURE(open_sender(client, AF_INET));
        ASSERT_EQ(client.set_nonblocking(true), 0);
        Paced server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.idle = true; // its write() takes nothing from the start
        server.start();
        const auto        server_at = qb::io::endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());
        const std::size_t one       = queued_size_of(3);
        ASSERT_EQ(client.write("ask", 3, server_at), 3);
        ASSERT_GT(qb::io::socket::handle_read_ready(server.transport().native_handle(), 5000ms), 0);
        qb::io::async::run(EVRUN_NOWAIT);
        ASSERT_EQ(server.received, 1u);
        EXPECT_EQ(server.idled, 1u) << "the pass that read the request called a write() that takes nothing more than once";
        EXPECT_EQ(server.pendingWrite(), one);
        EXPECT_TRUE(server.is_reading()) << "the object stopped reading behind a write() that took nothing";
        EXPECT_TRUE(server.is_writing()) << "nothing asks for the write() that took nothing";

        for (int request = 0; request < 3; ++request) {
            ASSERT_EQ(client.write("ask", 3, server_at), 3);
        }
        ASSERT_GT(qb::io::socket::handle_read_ready(server.transport().native_handle(), 5000ms), 0);
        constexpr std::size_t passes = 50;
        const std::size_t     before = server.idled;
        for (std::size_t pass = 0; pass < passes; ++pass)
            qb::io::async::run(EVRUN_NOWAIT);
        EXPECT_EQ(server.received, 4u) << "the object is deaf while its write() takes nothing";
        EXPECT_GT(server.idled, before) << "the write() that takes nothing was never called again: the case proves nothing";
        EXPECT_LE(server.idled - before, passes) << "a pass called a write() that takes nothing more than once";
        EXPECT_EQ(server.writes, 0u);
        EXPECT_EQ(server.pendingWrite(), 4 * one);
        EXPECT_TRUE(server.is_reading());
        EXPECT_TRUE(server.is_writing());

        server.idle = false; // and writes again
        for (int pass = 0; pass < 50 && server.pendingWrite() != 0; ++pass)
            qb::io::async::run(EVRUN_NOWAIT);
        EXPECT_EQ(server.pendingWrite(), 0u);
        EXPECT_EQ(server.writes, 4u) << "one write a datagram queued";
        EXPECT_FALSE(server.is_writing());
        EXPECT_EQ(received_of(client, 4), 4u) << "what was held never arrived";
        EXPECT_EQ(server.dropped_writes(), 0u);
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();
}

#if !defined(_WIN32) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// A stock server that answers by name on an AF_UNIX path and writes what a pass left ITSELF, in
// `on(event::pending_write)` -- 3.3.0's loop --: a pass ends on its budget, its reads suspended for what it left; the
// handler empties the queue. The object reads again all the same: its own next pass gives the reads back whatever the
// queue has become, and tells the drain the handler made (`eos`, once: 3.3.0 told it at its next writability). Red
// before: the pass asked of the loop found no head to write and fed nothing, nothing was watched, and the object was
// deaf for good -- none of its next three requests read.
TEST(UdpDatagramOwnErrors, AServerThatWritesWhatAPassLeftItselfReadsItsNextRequests) {
    constexpr std::size_t budget = static_cast<std::size_t>(qb::io::async::detail::datagrams_a_pass), peers = 7, each = 10;
    ASSERT_GT(peers * each, budget) << "the case needs more than a pass writes";
    const unix_path                         server_path{"left-srv"}, client_path{"left-cli"};
    std::vector<std::unique_ptr<unix_path>> peer_paths;
    for (std::size_t i = 0; i < peers; ++i)
        peer_paths.push_back(std::make_unique<unix_path>("left-peer-" + std::to_string(i)));
    qb::io::async::init();
    {
        std::vector<qb::io::udp::socket> peer(peers);
        for (std::size_t i = 0; i < peers; ++i) {
            ASSERT_EQ(peer[i].bind_un(peer_paths[i]->path), 0) << "errno " << errno;
        }
        qb::io::udp::socket client;
        ASSERT_EQ(client.bind_un(client_path.path), 0) << "errno " << errno;
        WritesWhatAPassLeft server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0) << "errno " << errno;
        server.start();
        for (std::size_t i = 0; i < peers; ++i) {
            for (std::size_t n = 0; n < each; ++n) {
                ASSERT_TRUE(server.publish_to(peer_paths[i]->endpoint(), "x", 1));
            }
        }
        server.ready_to_write();
        for (int pass = 0; pass < 20 && server.pending_writes == 0; ++pass)
            qb::io::async::run(EVRUN_NOWAIT);
        ASSERT_EQ(server.pending_writes, 1u) << "no pass left anything to the handler: the case proves nothing";
        ASSERT_EQ(server.pendingWrite(), 0u) << "the handler did not write what the pass left";
        ASSERT_EQ(server.received, 0u);

        for (int request = 0; request < 3; ++request) {
            ASSERT_EQ(client.write("ping", 4, server_path.endpoint()), 4) << "errno " << errno;
        }
        EXPECT_TRUE(pump_until([&] { return server.received >= 3u; }, 2000ms))
            << "the object is deaf once its handler wrote what a pass left: " << server.received << " of 3 requests read, readability "
            << (server.is_reading() ? "watched" : "not watched") << ", writability " << (server.is_writing() ? "watched" : "not watched");
        EXPECT_EQ(server.received, 3u);
        EXPECT_TRUE(server.is_reading());
        EXPECT_FALSE(server.is_writing()) << "writability is watched with nothing queued";
        EXPECT_EQ(server.pending_writes, 1u);
        EXPECT_EQ(server.eos_events, 1u) << "the drain the handler made is told once";
        EXPECT_EQ(server.pendingWrite(), 0u);
    }
    qb::io::async::listener::current.clear();
}

// The same queue -- more than a pass writes, named to AF_UNIX destinations -- of an object that CLOSES AFTER IT
// DELIVERS: it reads no more, so the pass asked of the loop has no reads to give back, and is made all the same, for
// what is queued. Every datagram leaves, one pass an iteration, readability never watched again, and the object ends.
// (Nothing is watched for such a head while a pass is owed: a pass that waited for reads it could give back never
// came, and the object never ended.)
TEST(UdpDatagramOwnErrors, WhatAnObjectThatClosesAfterItDeliversQueuedForAfUnixNamesBeyondAPassLeaves) {
    // Seven datagrams a peer: Linux keeps ten for an AF_UNIX socket that does not read (`net.unix.max_dgram_qlen`).
    constexpr std::size_t budget = static_cast<std::size_t>(qb::io::async::detail::datagrams_a_pass), peers = 20, each = 7;
    ASSERT_GT(peers * each, 2 * budget) << "the case needs more than two passes write";
    const unix_path                         server_path{"closing-srv"};
    std::vector<std::unique_ptr<unix_path>> peer_paths;
    for (std::size_t i = 0; i < peers; ++i)
        peer_paths.push_back(std::make_unique<unix_path>("closing-peer-" + std::to_string(i)));
    qb::io::async::init();
    {
        std::vector<qb::io::udp::socket> peer(peers);
        for (std::size_t i = 0; i < peers; ++i) {
            ASSERT_EQ(peer[i].bind_un(peer_paths[i]->path), 0) << "errno " << errno;
            ASSERT_EQ(peer[i].set_nonblocking(true), 0);
        }
        Paced server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0) << "errno " << errno;
        server.start();
        for (std::size_t i = 0; i < peers; ++i) {
            for (std::size_t n = 0; n < each; ++n) {
                ASSERT_TRUE(server.publish_to(peer_paths[i]->endpoint(), "x", 1));
            }
        }
        server.ready_to_write();
        server.close_after_deliver();
        ASSERT_NE(server.pendingWrite(), 0u);
        std::size_t passes = 0;
        for (; passes < 20 && server.pendingWrite() != 0; ++passes) {
            qb::io::async::run(EVRUN_NOWAIT);
            EXPECT_LE(server.writes, (passes + 1) * budget) << "a pass wrote more than its budget";
            if (server.pendingWrite() != 0) {
                EXPECT_FALSE(server.is_reading()) << "an object that closes after it delivers reads between two of its write passes";
            }
        }
        EXPECT_EQ(server.pendingWrite(), 0u) << "what a closing object queued beyond a pass never left";
        EXPECT_EQ(server.writes, peers * each);
        EXPECT_EQ(passes, (peers * each + budget - 1) / budget) << "one pass an iteration";
        EXPECT_TRUE(pump_until([&] { return server.disconnected_events != 0u; }, 2000ms)) << "the object never ended";
        EXPECT_EQ(server.disconnected_events, 1u);
        EXPECT_EQ(server.received, 0u);
        EXPECT_EQ(server.dropped_writes(), 0u);
        std::size_t arrived = 0;
        for (std::size_t i = 0; i < peers; ++i)
            arrived += take_all(peer[i]);
        EXPECT_EQ(arrived, peers * each);
    }
    qb::io::async::listener::current.clear();
}

// Two stock clients, one at each end of an AF_UNIX socket pair, in one loop, each with more datagrams of 1 KiB for
// the other than a pass writes: each ends its first pass on its budget, its reads suspended for what it left. Each
// gets its reads back at the loop's next iteration from its OWN next pass, whatever the system reports of its socket.
// LINUX is where it was red: past a quarter of its send buffer charged an AF_UNIX datagram socket is not reported
// writable until its peer has read -- and the peer, in the same state, read nothing: both waited for a writability
// for ever, not one datagram of either read (3.3.0 and the line before the pace: all of them). The case RUNS there,
// and holds its premise: both passes ended on their budget, and neither socket is reported writable. On macOS a pair
// refuses what its peer's buffer has no room for (ENOBUFS), which the transport drops and counts: there the case holds
// that both ends read again and that every datagram arrived or was counted -- a control, green before too.
TEST(UdpDatagramOwnErrors, TwoObjectsOnASocketPairWithMoreThanAPassWritesEachReadWhatTheOtherWrote) {
    constexpr std::size_t budget = static_cast<std::size_t>(qb::io::async::detail::datagrams_a_pass);
    const std::string     kib(1024, 'k');
    for (const std::size_t each : {std::size_t{80}, std::size_t{200}}) {
        SCOPED_TRACE(::testing::Message() << each << " datagrams of 1 KiB each way");
        int pair[2] = {-1, -1};
        ASSERT_EQ(::socketpair(AF_UNIX, SOCK_DGRAM, 0, pair), 0) << "errno " << errno;
        qb::io::async::init();
        {
            const clears_the_listener when_the_shape_ends;
            Client                    a, b;
            {
                qb::io::socket one, two;
                one           = pair[0];
                two           = pair[1];
                a.transport() = qb::io::udp::socket(std::move(one));
                b.transport() = qb::io::udp::socket(std::move(two));
            }
            ASSERT_EQ(a.transport().set_nonblocking(true), 0);
            ASSERT_EQ(b.transport().set_nonblocking(true), 0);
            a.start();
            b.start();
            for (std::size_t i = 0; i < each; ++i) {
                ASSERT_TRUE(a.qb::io::transport::udp::publish(kib.data(), kib.size()));
                ASSERT_TRUE(b.qb::io::transport::udp::publish(kib.data(), kib.size()));
            }
            a.ready_to_write();
            b.ready_to_write();
            qb::io::async::run(EVRUN_NOWAIT);
            ASSERT_EQ(a.writes, budget) << "the first pass of one end did not end on its budget: the case proves nothing";
            ASSERT_EQ(b.writes, budget) << "the first pass of the other end did not end on its budget: the case proves nothing";
            ASSERT_NE(a.pendingWrite(), 0u);
            ASSERT_NE(b.pendingWrite(), 0u);
#if defined(__linux__)
            ASSERT_FALSE(reported_writable(a.transport().native_handle()))
                << "the socket is reported writable with a budget of datagrams unread: a writability would come, and the case proves nothing";
            ASSERT_FALSE(reported_writable(b.transport().native_handle()));
#endif
            EXPECT_TRUE(pump_until(
                [&] {
                    return a.pendingWrite() == 0 && b.pendingWrite() == 0 && a.received.size() + b.dropped_writes() >= each
                           && b.received.size() + a.dropped_writes() >= each;
                },
                5000ms))
                << "one end read " << a.received.size() << " of " << each << " and still queues " << a.pendingWrite() << " octets, readability "
                << (a.is_reading() ? "watched" : "not watched") << "; the other read " << b.received.size() << " and still queues "
                << b.pendingWrite() << " octets, readability " << (b.is_reading() ? "watched" : "not watched");
            EXPECT_TRUE(a.is_reading());
            EXPECT_TRUE(b.is_reading());
            EXPECT_FALSE(a.is_writing());
            EXPECT_FALSE(b.is_writing());
            EXPECT_EQ(a.received.size() + b.dropped_writes(), each);
            EXPECT_EQ(b.received.size() + a.dropped_writes(), each);
#if defined(__linux__)
            EXPECT_EQ(a.received.size(), each) << "a datagram a pair's end wrote never arrived";
            EXPECT_EQ(b.received.size(), each);
            EXPECT_EQ(a.dropped_writes() + b.dropped_writes(), 0u);
#endif
            EXPECT_EQ(a.disconnected_events + b.disconnected_events, 0u);
        }
    }
}
#endif

// A handler that answers in several datagrams, then ENDS its object -- `disconnect()`, `stop()` --: every datagram
// queued by then leaves, in the dispatch that ended it, however it was queued and however many (red before: the
// first one alone -- 3.3.0's statements were one datagram, delivered whole; held by a mutant: the last pass keeps
// the budget of any other). Past the budget of a pass too: nothing comes after the pass of an object that ends.
TEST(UdpDatagramOwnErrors, EveryDatagramAHandlerQueuedBeforeItEndedItsObjectLeaves) {
    for (const ends then : {ends::disconnects, ends::stops}) {
        for (const queued how : {queued::statements, queued::publish, queued::publish_to, queued::raw}) {
            for (const std::size_t per_request : {2u, 3u, 64u, 70u, 200u}) {
                SCOPED_TRACE(::testing::Message() << (then == ends::disconnects ? "disconnect()" : "stop()") << ", queued by "
                                                  << static_cast<int>(how) << ", " << per_request << " datagrams");
                qb::io::async::init();
                {
                    qb::io::udp::socket client, other;
                    ASSERT_NO_FATAL_FAILURE(open_sender(client, AF_INET));
                    ASSERT_NO_FATAL_FAILURE(open_sender(other, AF_INET));
                    ASSERT_EQ(client.set_nonblocking(true), 0);
                    ASSERT_EQ(other.set_nonblocking(true), 0);
                    Paced server;
                    ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
                    ASSERT_EQ(server.transport().set_buffer_size(1u << 20), 0);
                    server.per_request = per_request;
                    server.how         = how;
                    server.several     = how == queued::raw;
                    server.other       = qb::io::endpoint().as_in("127.0.0.1", other.local_endpoint().port());
                    server.then        = then;
                    server.start();
                    const auto server_at = qb::io::endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());
                    ASSERT_EQ(client.write("ask", 3, server_at), 3);
                    ASSERT_GT(qb::io::socket::handle_read_ready(server.transport().native_handle(), 5000ms), 0);
                    qb::io::async::run(EVRUN_NOWAIT); // the dispatch that hands the request over, and the end it fed
                    ASSERT_EQ(server.received, 1u);
                    EXPECT_EQ(server.writes, per_request) << "the last pass of the object did not write what its handler queued";
                    EXPECT_EQ(server.pendingWrite(), 0u) << "a datagram queued before the end stayed queued";
                    EXPECT_EQ(server.disconnected_events, then == ends::disconnects ? 1u : 0u);
                    std::size_t got = 0;
                    for (int more = 0; more < 2000 && (got += take_all(client) + take_all(other)) < per_request; ++more)
                        static_cast<void>(qb::io::socket::handle_read_ready(client.native_handle(), 1ms));
                    EXPECT_EQ(got, per_request) << "a datagram queued before the end never arrived";
                    EXPECT_EQ(server.dropped_writes(), 0u);
                }
                qb::io::async::listener::current.clear();
            }
        }
    }
}

// What the SOCKET refuses of the last pass stays queued for the restart, as before: a handler queues three
// datagrams and disconnects, the socket takes the first and refuses the second -- a would-block. The object ends
// with two queued, and, started again, sends them.
TEST(UdpDatagramOwnErrors, WhatTheSocketRefusesOfAnEndingObjectsLastPassStaysForItsRestart) {
    qb::io::async::init();
    {
        qb::io::udp::socket client, other;
        ASSERT_NO_FATAL_FAILURE(open_sender(client, AF_INET));
        ASSERT_NO_FATAL_FAILURE(open_sender(other, AF_INET));
        ASSERT_EQ(client.set_nonblocking(true), 0);
        Paced server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.per_request   = 3;
        server.then          = ends::disconnects;
        const auto server_at = qb::io::endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());
        server.start();
        ASSERT_EQ(client.write("ask", 3, server_at), 3);
        ASSERT_GT(qb::io::socket::handle_read_ready(server.transport().native_handle(), 5000ms), 0);
        const std::size_t one = queued_size_of(3);
        server.refuse_after   = 1; // the first write of the pass is taken, every one after it refused
        qb::io::async::run(EVRUN_NOWAIT);
        ASSERT_EQ(server.received, 1u);
        EXPECT_EQ(server.writes, 1u) << "the socket refused from the second write on";
        EXPECT_EQ(server.refused, 1u) << "the last pass went on writing into a socket that refuses";
        EXPECT_EQ(server.disconnected_events, 1u);
        EXPECT_EQ(server.pendingWrite(), 2 * one) << "what the socket refused did not stay queued";
        EXPECT_EQ(received_of(client, 1), 1u);
        server.refuse_after = static_cast<std::size_t>(-1);
        server.then         = ends::never;
        ASSERT_NO_FATAL_FAILURE(open_again(server));
        server.start();
        EXPECT_TRUE(pump_until([&] { return server.pendingWrite() == 0u; }, 2000ms))
            << "what stayed queued never left once the object was started again";
        EXPECT_EQ(received_of(client, 2), 2u) << "the two datagrams the socket had refused";
        EXPECT_EQ(server.writes, 3u);
        EXPECT_EQ(server.dropped_writes(), 0u);
    }
    qb::io::async::listener::current.clear();
}

// The mark of a raw build that was cut is a record as any for what ends an object and for what starts it again: the
// head of the queue of a handler that then answers twice and disconnects, it is retired by the last pass -- one
// write, counted, nothing of the build sent --, and the two answers behind it leave; with a socket that refuses that
// last pass it stays queued, the head, with the answers, and the object started again retires it and sends them.
TEST(UdpDatagramOwnErrors, AMarkAtTheHeadOfAnEndingObjectsQueueIsRetiredByItsLastPassOrAtItsRestart) {
    const std::size_t one = queued_size_of(3), mark = queued_size_of(0);
    for (const bool refused_first : {false, true}) {
        SCOPED_TRACE(refused_first ? "the socket refuses the last pass: the mark is the head at the restart"
                                   : "the mark is the head of the last pass");
        qb::io::async::init();
        {
            qb::io::udp::socket client, other;
            ASSERT_NO_FATAL_FAILURE(open_sender(client, AF_INET));
            ASSERT_NO_FATAL_FAILURE(open_sender(other, AF_INET));
            ASSERT_EQ(client.set_nonblocking(true), 0);
            Paced server;
            ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
            server.per_request   = 2;
            server.cuts_first    = true;
            server.then          = ends::disconnects;
            const auto server_at = qb::io::endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());
            server.start();
            ASSERT_EQ(client.write("ask", 3, server_at), 3);
            ASSERT_GT(qb::io::socket::handle_read_ready(server.transport().native_handle(), 5000ms), 0);
            if (refused_first)
                server.refuse_after = 0; // the socket takes nothing of the last pass
            qb::io::async::run(EVRUN_NOWAIT);
            ASSERT_EQ(server.received, 1u);
            EXPECT_EQ(server.peak, mark + 2 * one) << "the handler did not leave a mark and two answers";
            EXPECT_EQ(server.disconnected_events, 1u);
            if (refused_first) {
                EXPECT_EQ(server.writes, 0u);
                EXPECT_EQ(server.pendingWrite(), mark + 2 * one) << "what the socket refused did not stay queued, the mark first";
                EXPECT_EQ(server.dropped_writes(), 0u) << "a mark was counted before a write() met it";
                server.refuse_after = static_cast<std::size_t>(-1);
                server.then         = ends::never;
                server.cuts_first   = false;
                ASSERT_NO_FATAL_FAILURE(open_again(server));
                server.start();
                EXPECT_TRUE(pump_until([&] { return server.pendingWrite() == 0u; }, 2000ms))
                    << "a queue whose head is a mark never left once the object was started again";
            }
            EXPECT_EQ(server.pendingWrite(), 0u) << "the last pass stopped at the mark";
            EXPECT_EQ(server.writes, 3u) << "one write for the mark, one an answer";
            EXPECT_EQ(server.dropped_writes(), 1u) << "the build that was cut is counted once";
            EXPECT_EQ(received_of(client, 2), 2u) << "the two answers queued behind the mark";
            EXPECT_EQ(take_all(client), 0u) << "something of the build that was cut left";
        }
        qb::io::async::listener::current.clear();
    }
}

// An object destroyed after the pass of a handler that answered in several datagrams: they have left, the pass
// wrote them (red before: the first alone). Up to the budget of a pass -- an object that does not end has its other
// passes, and one destroyed before them takes what is still queued with it, as it takes anything queued.
TEST(UdpDatagramOwnErrors, WhatAHandlerQueuedHasLeftWhenItsObjectIsDestroyedAfterThePass) {
    constexpr std::size_t budget = static_cast<std::size_t>(qb::io::async::detail::datagrams_a_pass);
    for (const std::size_t per_request : {std::size_t{3}, budget, budget + 6}) {
        SCOPED_TRACE(::testing::Message() << per_request << " datagrams");
        qb::io::async::init();
        {
            qb::io::udp::socket client, other;
            ASSERT_NO_FATAL_FAILURE(open_sender(client, AF_INET));
            ASSERT_NO_FATAL_FAILURE(open_sender(other, AF_INET));
            ASSERT_EQ(client.set_nonblocking(true), 0);
            auto server = std::make_unique<Paced>();
            ASSERT_EQ(server->transport().bind_v4(0, "127.0.0.1"), 0);
            server->per_request  = per_request;
            const auto server_at = qb::io::endpoint().as_in("127.0.0.1", server->transport().local_endpoint().port());
            server->start();
            ASSERT_EQ(client.write("ask", 3, server_at), 3);
            ASSERT_GT(qb::io::socket::handle_read_ready(server->transport().native_handle(), 5000ms), 0);
            qb::io::async::run(EVRUN_NOWAIT);
            ASSERT_EQ(server->received, 1u);
            server.reset();
            const std::size_t left = std::min(per_request, budget);
            EXPECT_EQ(received_of(client, left), left) << "a datagram the handler queued was lost with the object";
            EXPECT_LE(qb::io::socket::handle_read_ready(client.native_handle(), 200ms), 0)
                << "a datagram past the pass's budget left after the object";
        }
        qb::io::async::listener::current.clear();
    }
}

#if defined(__linux__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// What the write half of a dispatch leaves for its BUDGET, behind a head named to an AF_UNIX destination, has its
// pass asked of the loop, as before -- never a writability beside it (a pin; a mutant: the write
// half watches writability for a head that has its pass -- a pin of the watcher's mask, as the case above: a head kept
// for a would-block has writability watched for it by that path itself). The socket reads WRITABLE here, where a
// writability watched would come: the peer is connected to the server, which lifts its queue's limit, and has read
// what the pass wrote.
// "burst" queues 70 datagrams: the dispatch's pass writes 64, and the six others leave at the pass asked.
TEST(UdpDatagramOwnErrors, WhatAnAfUnixServersWriteHalfLeavesForItsBudgetHasItsPassAsked) {
    unix_path server_path{"half-srv"}, next_path{"half-next"};
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        ASSERT_EQ(server.transport().set_buffer_size(1u << 20), 0); // room for the burst, whatever the host's default
        server.start();
        const qb::io::endpoint to = server_path.endpoint();
        const int              fd = server.transport().native_handle();

        qb::io::socket generic;
        ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
        ASSERT_EQ(generic.bind(next_path.endpoint()), 0);
        ASSERT_EQ(generic.connect(to), 0); // connected to the server: no queue limit for what the server sends it
        qb::io::udp::socket next(std::move(generic));
        ASSERT_EQ(next.write("burst", 5, qb::io::endpoint{}), 5);
        for (int pass = 0; pass < 5000 && server.received.empty(); ++pass) {
            qb::io::async::run(EVRUN_NOWAIT);
            if (server.received.empty())
                std::this_thread::sleep_for(1ms);
        }
        ASSERT_EQ(server.received.size(), 1u) << "the server never handled the burst";
        EXPECT_EQ(server.writes, 64u) << "the pass of the dispatch did not stop at its budget";
        ASSERT_GT(server.pendingWrite(), 0u) << "one pass wrote the whole burst: the case proves nothing";
        std::vector<std::string> got = drain(next), expected;
        for (int i = 0; i < kBurst; ++i)
            expected.push_back(burst_word(i));
        ASSERT_TRUE(reported_writable(fd)) << "the server's socket reads unwritable: a writability watched would never come, "
                                              "and the case proves nothing";
        EXPECT_FALSE(server.is_writing()) << "a head that has its pass asked of the loop had writability watched beside it";
        EXPECT_TRUE(pump_until(
            [&] {
                auto now = drain(next);
                got.insert(got.end(), now.begin(), now.end());
                return got.size() >= expected.size() || server.disconnected_events > 0;
            },
            2000ms))
            << "only " << got.size() << " of the " << kBurst << " answers left";
        EXPECT_EQ(got, expected);
        EXPECT_EQ(server.writes, static_cast<std::size_t>(kBurst)) << "a datagram was written twice, or refused";
        EXPECT_FALSE(server.is_writing()) << "the drain did not go back to readability alone";
        EXPECT_EQ(server.dropped_writes(), 0u);
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();
}
#endif

// A raw build that something else sealed -- another destination, a `publish_to()` -- waits on a server until
// `ready_to_write()`: the expression after it asks for it only when its own beginning seals it (a pin of the
// texts).
TEST(UdpDatagramOwnErrors, ARawBuildSomethingElseSealedWaitsOnAServerUntilItIsAskedFor) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer, other;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        ASSERT_NO_FATAL_FAILURE(open_receiver(other));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        a_raw_build_something_else_sealed_waits_until_asked(server, peer, other);
    }
    qb::io::async::listener::current.clear();
}

// The same for a write-only object, where nothing ever reads: it waits for ever.
TEST(UdpDatagramOwnErrors, ARawBuildSomethingElseSealedWaitsOnAWriteOnlyObjectUntilItIsAskedFor) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer, other;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        ASSERT_NO_FATAL_FAILURE(open_receiver(other));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        a_raw_build_something_else_sealed_waits_until_asked(writer, peer, other);
    }
    qb::io::async::listener::current.clear();
}

// A builder made where one never ended -- what a program that mixes NDEBUG leaves in the table of passes, its
// Release destructor kept by the linker -- is held to its OWN pass: in a build without NDEBUG, a table with neither
// the drop nor the mark stops a correct program at the seventeenth (red there); a pin in every build: each
// construction drops its address's entries, and a builder reads the table only when its own constructor kept it there.
TEST(UdpDatagramOwnErrors, AWriteOnlyObjectsBuilderMadeWhereOneNeverEndedIsHeldToItsOwnPass) {
    on_a_write_only_object(a_builder_made_where_one_never_ended_is_held_to_its_own_pass);
}

// ---- what the construction's drop is for; an operand's put that touches its own object -----------------------------

// A builder held across a pass after twenty others never ended at ONE address is still held to its expression --
// the construction drops what the table holds of its address, or those twenty fill it and nothing is checked any more:
// in a build without NDEBUG the program stops (a mutant, a construction that drops nothing: it does not die).
TEST(UdpDatagramOwnErrorsDeathTest, AWriteOnlyObjectsBuilderHeldAcrossAPassWhereOthersNeverEndedIsHeldToItsExpression) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
#ifndef NDEBUG
    qb::io::test::drain_log_writer_before_fork(); // a --gtest_repeat pass follows this binary's logging cases (Huly QB-1206)
#endif
    EXPECT_DEBUG_DEATH(on_a_write_only_object(a_builder_held_across_a_pass_where_others_never_ended_is_held_to_its_expression),
                       kHeldAcrossAPass);
}

// The check's bound: a builder made while sixteen are alive is not kept, so it is never checked -- held across a
// pass, nothing stops it, in any build (a pin: the side of the check a build of ONE mode
// reaches for an unmarked builder -- the mutant of the mark's test is a program's whose units mix NDEBUG).
TEST(UdpDatagramOwnErrors, AWriteOnlyObjectsBuilderMadePastTheSixteenthAliveIsNotChecked) {
    on_a_write_only_object(a_builder_made_past_the_sixteenth_alive_is_not_checked);
}

// An operand's PUT may publish to another object -- both datagrams whole, in every build --, and must not touch the
// object it is put into: a build without NDEBUG stops the program at the touch (3.3 wrote the record's sizes where
// no record is: red there in a build without NDEBUG, which does not die on an assert; an assert after the put stops
// it late, one at the `publish_to()` stops it there: a mutant, that assert gone). A
// release build compiles no check and the misuse is undefined there: it is not run.
TEST(UdpDatagramOwnErrorsDeathTest, AnOperandsPutThatTouchesItsOwnObjectStopsABuildWithoutNdebug) {
    on_a_write_only_object(a_put_that_publishes_to_another_object_leaves_both_datagrams);
#ifndef NDEBUG
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    qb::io::test::drain_log_writer_before_fork(); // a --gtest_repeat pass follows this binary's logging cases (Huly QB-1206)
    EXPECT_DEATH(on_a_write_only_object(a_put_that_publishes_to_its_own_object), "put touched the transport it is put into: a publish_to");
#endif
}

// EVERY touch a put makes of its own object is stopped where it is made, in a build without
// NDEBUG -- the two an assert after the put lets pass among them: a raw `out()` append (the nested append
// released the record's padding a second time: nine octets sent for "yx") and a `publish_to()` that a throw follows
// (no line after the put is reached; the cut freed nothing and the record stayed queued, half-written). Each touch
// dies at its OWN assert: with the assert after the put alone, `failed to die` or another assert's words for the first
// two, and under the mutant that removes that one assert (seven, one a touch); the chain's push removed, and two puts
// one inside the other, a mutant each. The last statement is what the assert after the put is kept for -- a queue
// emptied through the base type, which no member of the transport sees (a mutant). Then, in EVERY build, the other
// polarity: a put may touch another transport, and what touches nothing of its own is no touch (a mutant). The
// forbidden puts are not run in a release build: undefined behaviour there, said in the texts.
TEST(UdpDatagramOwnErrorsDeathTest, AnOperandsPutIsStoppedWhereItTouchesItsOwnObject) {
#ifndef NDEBUG
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    qb::io::test::drain_log_writer_before_fork(); // a --gtest_repeat pass follows this binary's logging cases (Huly QB-1206)
    struct touch_t {
        put_touch   how;
        char const *where; ///< what its own assert prints: plain words
    };
    static constexpr touch_t touches[] = {
        {put_touch::raw_append, "put touched the transport it is put into: a raw append"},
        {put_touch::publish_to_then_throw, "put touched the transport it is put into: a publish_to"},
        {put_touch::expression, "put touched the transport it is put into: a seal by its async object"},
        {put_touch::write, "put touched the transport it is put into: a write"},
        {put_touch::another_destination, "put touched the transport it is put into: another destination"},
        {put_touch::close, "put touched the transport it is put into: a close"},
        {put_touch::read, "put touched the transport it is put into: a read that delivered"},
        {put_touch::empties_the_queue, "put touched the datagram it is put into"}, // the assert after the put: the same words
    };
    for (const auto &touch : touches) {
        SCOPED_TRACE(touch.where);
        EXPECT_DEATH(on_a_write_only_object(
                         [&](OutputOnly &writer, qb::io::transport::udp &peer) { a_put_that_touches_its_own_object(writer, peer, touch.how); }),
                     touch.where);
    }
    {
        SCOPED_TRACE("two puts, one inside the other: the inner one touches the transport of the outer");
        EXPECT_DEATH(on_a_write_only_object(a_put_whose_nested_put_touches_the_first_object),
                     "put touched the transport it is put into: a publish_to");
    }
    // A put that feeds the builder it is put into, once that builder's admission refuses, has its datagram CUT under it
    // -- a touch too. Asserted after the put alone, it reads "threw an exception" with a throw behind it (no line after
    // the put is reached); without, death after the put, with the words kept for a queue emptied through the base type.
    // Each dies AT the cut now (a mutant holds it).
    struct fed_t {
        bool        at_the_cap, then_throws;
        char const *what;
    };
    static constexpr fed_t feeds[] = {
        {false, true, "a put that ends its object, feeds its own builder, then throws"},
        {true, true, "a put that sets its queue at the cap, feeds its own builder, then throws"},
        {false, false, "a put that ends its object and feeds its own builder"},
        {true, false, "a put that sets its queue at the cap and feeds its own builder"},
    };
    for (const auto &fed : feeds) {
        SCOPED_TRACE(fed.what);
        EXPECT_DEATH(on_a_write_only_object([&](OutputOnly &writer, qb::io::transport::udp &) {
                         a_put_that_feeds_the_builder_it_is_put_into(writer, fed.at_the_cap, fed.then_throws);
                     }),
                     "put touched the transport it is put into: a cut by its async object");
    }
#endif
    on_a_write_only_object(a_put_may_touch_another_transport_and_nothing_of_its_own);
}

// The texts say "no read" from a put; what is asserted is a read that DELIVERS. One that
// delivers nothing -- a would-block, a datagram dropped and counted -- touches nothing of the datagram: a pin in every
// build, each expression its one datagram (a mutant, the assert moved to `read()`'s entry: a build without NDEBUG
// stops at the first).
TEST(UdpDatagramOwnErrors, AReadFromAnOperandsPutThatDeliversNothingIsNoTouch) {
    on_a_write_only_object(a_read_from_a_put_that_delivers_nothing_is_no_touch);
}

// On an object that reads, the destination after a suspension is the sender of the LAST datagram read -- every read
// that delivers sets it, as in 3.3 --, so the bare remedy `auto v = co_await f(); *this << a << v;` answers that
// sender. The texts' shape saves `getSource()` before the await and sets it again after: A reads its answer, B nothing.
// The bare shape is pinned too: B reads A's answer -- the hazard the texts name, which the code leaves as it is. A's
// request is answered once B's datagram has been read (the server awaits it: `looked_up()`), never on a clock.
TEST(UdpDatagramOwnErrors, AServersAnswerAfterAnAwaitGoesToTheSourceItSavedBeforeIt) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer_a, peer_b;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer_a));
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer_b));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        const auto server_at = qb::io::endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());
        for (const bool saved : {true, false}) {
            SCOPED_TRACE(saved ? "the texts' shape: the source saved before the await" : "the bare shape");
            const std::string_view request = saved ? "lookup" : "lookup-unsaved";
            const std::size_t      handed = server.received.size(), answered = server.answered;
            ASSERT_EQ(peer_a.transport().write(request.data(), request.size(), server_at), static_cast<int>(request.size()));
            ASSERT_TRUE(pump_until([&] { return server.received.size() > handed; })) << "A's request was never read";
            ASSERT_EQ(peer_b.transport().write("noted", 5, server_at), 5);
            ASSERT_TRUE(pump_until([&] { return server.answered > answered && server.pendingWrite() == 0u; }))
                << "the answer after the await never left";
            if (saved) {
                EXPECT_EQ(datagram_within(peer_a, 1000ms), "answer:42") << "the answer did not reach the source saved before the await";
                EXPECT_EQ(datagram_within(peer_b, 200ms), "<nothing>") << "the answer went to the last sender read";
            } else {
                EXPECT_EQ(datagram_within(peer_b, 1000ms), "answer:42") << "the bare shape no longer answers the last sender read";
                EXPECT_EQ(datagram_within(peer_a, 200ms), "<nothing>");
            }
        }
        EXPECT_EQ(server.disconnected_events, 0u);
        qb::io::async::listener::current.reset_coro_scheduler(); // a frame a failure left suspended, before the server
    }
    qb::io::async::listener::current.clear();
}

#endif // QB_DATAGRAM_CASES == 3

#if QB_DATAGRAM_CASES == 1 // datagram-own-errors, its last section

// ---- the raw transport keeps its own seals alone: its caller's write() is its boundary -----------------------------

// Through the raw transport (`out() << x`, no async object): an operand that THROWS cuts its datagram (red with no
// cut -- 141 octets left, an EMPTY datagram sent, then octets no record described), and so does a refusal;
// the cut datagram is refused -- `out()` named alone begins no record for it, an append begins no datagram, the
// same destination set again seals nothing -- until a seal: `write()`, `close()` (a mutant holds each of these).
// The datagrams queued before it are left as they were. And `out()` begins no record past the write-buffer cap
// (a mutant holds it).
// What the cut LEAVES changed with the rule that one refused message costs that message alone (below): a mark, one a
// build however many of its operands are refused after the cut -- a record of no payload, which `pendingWrite()`
// counts --, where this case pinned an empty queue; the `write()` that seals the cut retires the mark, counts the
// build and answers `ErrDatagramDropped`, where it pinned 0 and no count. Nothing of the build leaves, as before.
TEST(UdpDatagramOwnErrors, ARawTransportsCutDatagramIsRefusedUntilItsNextSeal) {
    qb::io::transport::udp receiver;
    ASSERT_NO_FATAL_FAILURE(open_receiver(receiver));
    const qb::io::endpoint to = loopback_of(receiver);
    qb::json               no_utf8;
    no_utf8["k"] = std::string("\xff");
    for (const bool begun : {false, true}) {
        SCOPED_TRACE(begun ? "\"ab\" under construction" : "nothing under construction");
        qb::io::transport::udp t;
        ASSERT_TRUE(t.transport().init(AF_INET));
        t.setDestination(to);
        if (begun)
            t.out() << std::string_view("ab");
        const std::size_t mark = queued_size_of(0);
        EXPECT_THROW(t.out() << no_utf8, qb::json::exception) << "the json put did not throw: the case proves nothing";
        EXPECT_EQ(t.pendingWrite(), mark) << "the put that threw left octets queued, or no mark of its cut";
        static_cast<void>(t.out());
        EXPECT_EQ(t.pendingWrite(), mark) << "out() began a record for the datagram that was cut";
        t.out() << std::string_view("tail");
        EXPECT_EQ(t.pendingWrite(), mark) << "an append to the datagram that was cut began a datagram of its own, or left a second mark";
        t.setDestination(to);
        t.out() << std::string_view("tail");
        EXPECT_EQ(t.pendingWrite(), mark) << "the same destination set again sealed the datagram that was cut";
        EXPECT_EQ(t.dropped_writes(), 0u) << "the build was counted before the write() that retires its mark";
        EXPECT_EQ(t.write(), qb::io::ErrDatagramDropped) << "the write() that met the mark did not say that a build was dropped";
        EXPECT_EQ(t.pendingWrite(), 0u) << "the mark was not retired";
        EXPECT_EQ(t.dropped_writes(), 1u);
        t.out() << std::string_view("ok"); // write() sealed the cut
        EXPECT_EQ(t.pendingWrite(), queued_size_of(2)) << "what follows the write() that sealed the cut was refused";
        EXPECT_EQ(t.write(), 2);
        EXPECT_EQ(datagram_within(receiver, 1000ms), "ok");
        EXPECT_EQ(datagram_within(receiver, 200ms), "<nothing>") << "something of the datagram that was cut left";
        EXPECT_EQ(t.dropped_writes(), 1u);
    }
    {
        SCOPED_TRACE("a datagram queued before the one cut, then a close");
        qb::io::transport::udp t;
        ASSERT_TRUE(t.transport().init(AF_INET));
        t.setDestination(to);
        ASSERT_NE(t.publish_to(to, "first", 5), nullptr);
        const std::size_t mark = queued_size_of(0);
        t.out() << std::string_view("ab") << std::string(qb::io::udp::socket::MaxDatagramSize, 'x');
        EXPECT_EQ(t.pendingWrite(), queued_size_of(5) + mark) << "the cut took more than its datagram, or left something of it but its mark";
        EXPECT_EQ(t.write(), 5);
        EXPECT_EQ(datagram_within(receiver, 1000ms), "first");
        t.out() << std::string_view("cd") << std::string(qb::io::udp::socket::MaxDatagramSize, 'x');
        ASSERT_EQ(t.pendingWrite(), 2 * mark) << "two builds were cut, one before the write() that sealed it and one after: a mark each";
        t.close(); // a seal, and the queue emptied: the marks go with it, uncounted as what a close() empties is
        ASSERT_TRUE(t.transport().init(AF_INET));
        t.out() << std::string_view("ef");
        EXPECT_EQ(t.pendingWrite(), queued_size_of(2)) << "what follows the close() of a transport whose datagram was cut was refused";
        EXPECT_EQ(t.write(), 2);
        EXPECT_EQ(datagram_within(receiver, 1000ms), "ef");
        EXPECT_EQ(datagram_within(receiver, 200ms), "<nothing>");
    }
    {
        SCOPED_TRACE("out() at the write-buffer cap's edge");
        qb::io::transport::udp t;
        ASSERT_TRUE(t.transport().init(AF_INET));
        t.setDestination(to);
        const std::size_t one = queued_size_of(8), none = queued_size_of(0);
        t.set_max_write_buffer_size(one + none - 8);
        ASSERT_NE(t.publish_to(to, "12345678", 8), nullptr);
        static_cast<void>(t.out());
        EXPECT_EQ(t.pendingWrite(), one) << "out() began a record past the write-buffer cap";
        EXPECT_EQ(t.write(), 8);
        EXPECT_EQ(t.write(), 0) << "a record out() began past the cap was sent: an EMPTY datagram";
        EXPECT_EQ(datagram_within(receiver, 1000ms), "12345678");
        EXPECT_EQ(datagram_within(receiver, 200ms), "<nothing>");
    }
}

// One refused message costs that message alone, with 3.3.0's idiom on the bare transport: `t.out() << m; while
// (t.pendingWrite()) t.write();`, with and without a `setDestination()` to the same peer before each message. "one",
// a message nothing can take, "three", "four", "five": four are sent. The message is refused for its SIZE (70 000
// octets, past `MaxDatagramSize`) or for the write-buffer CAP on an empty queue. Red before, the four shapes: "one"
// alone arrived -- the build cut on an empty queue left nothing, the loop never called `write()`, the cut was never
// sealed, and "three", "four" and "five" were appended to it and refused. The mark the cut leaves is what the loop
// meets: one `write()` retires it, counts the build and answers `ErrDatagramDropped` -- five calls for five messages.
TEST(UdpDatagramOwnErrors, OneMessageARawTransportRefusesCostsThatMessageAlone) {
    qb::io::transport::udp receiver;
    ASSERT_NO_FATAL_FAILURE(open_receiver(receiver));
    const qb::io::endpoint to = loopback_of(receiver);
    for (const bool for_the_cap : {false, true}) {
        for (const bool named_again : {false, true}) {
            SCOPED_TRACE(::testing::Message() << (for_the_cap ? "refused for the write-buffer cap" : "refused for its size")
                                              << (named_again ? ", the same destination set before each message" : ""));
            qb::io::transport::udp t;
            ASSERT_TRUE(t.transport().init(AF_INET));
            t.setDestination(to);
            if (for_the_cap)
                t.set_max_write_buffer_size(queued_size_of(64)); // "three" fits, 2000 octets do not
            const std::string              refused(for_the_cap ? 2000u : 70000u, 'x');
            const std::vector<std::string> messages = {"one", refused, "three", "four", "five"};
            int                            calls = 0, dropped = 0;
            for (auto const &message : messages) {
                if (named_again)
                    t.setDestination(to);
                t.out() << message;
                while (t.pendingWrite()) {
                    ASSERT_LT(++calls, 32) << "the idiom's loop does not end";
                    if (t.write() == qb::io::ErrDatagramDropped)
                        ++dropped;
                }
            }
            for (char const *sent : {"one", "three", "four", "five"})
                EXPECT_EQ(datagram_within(receiver, 1000ms), sent);
            EXPECT_EQ(datagram_within(receiver, 200ms), "<nothing>") << "something of the refused message left";
            EXPECT_EQ(calls, 5) << "one write() a message: the refused one's retires its mark";
            EXPECT_EQ(dropped, 1) << "the write() that met the refused message did not say so";
            EXPECT_EQ(t.dropped_writes(), 1u) << "the refused message is not counted";
        }
    }
}

// Nothing of a refused raw build ever leaves, whatever its shape -- one expression `out() << a << BIG << c`, a proxy
// held by name over several statements, several `out()` statements --, closed by one `write()`: no datagram, that
// `write()` answers `ErrDatagramDropped`, and `dropped_writes()` says one, however many operands were refused after the
// cut (one mark a build). Then the next build leaves. With a datagram queued before the build: it leaves, alone. Red
// before by the count and the answer (0 and 0: nothing told the caller a build was dropped); what leaves is held by a
// mutant (a seal by `out()`: "c" left alone).
TEST(UdpDatagramOwnErrors, NothingOfARawBuildThatWasRefusedEverLeaves) {
    qb::io::transport::udp receiver;
    ASSERT_NO_FATAL_FAILURE(open_receiver(receiver));
    const qb::io::endpoint to = loopback_of(receiver);
    const std::string      big(qb::io::udp::socket::MaxDatagramSize + 1u, 'x');
    for (const int shape : {0, 1, 2}) {
        for (const bool one_before : {false, true}) {
            SCOPED_TRACE(::testing::Message() << (shape == 0   ? "one expression"
                                                  : shape == 1 ? "a proxy held by name"
                                                               : "several out() statements")
                                              << (one_before ? ", a datagram queued before it" : ""));
            qb::io::transport::udp t;
            ASSERT_TRUE(t.transport().init(AF_INET));
            t.setDestination(to);
            if (one_before) {
                ASSERT_NE(t.publish_to(to, "first", 5), nullptr);
            }
            if (shape == 0) {
                t.out() << std::string_view("a") << big << std::string_view("c");
            } else if (shape == 1) {
                auto &build = t.out();
                build << std::string_view("a");
                build << big;
                build << std::string_view("c");
                build << big;
            } else {
                t.out() << std::string_view("a");
                t.out() << big;
                t.out() << std::string_view("c");
            }
            EXPECT_EQ(t.pendingWrite(), (one_before ? queued_size_of(5) : 0u) + queued_size_of(0))
                << "the build left more than one mark, or none";
            if (one_before) {
                EXPECT_EQ(t.write(), 5);
                EXPECT_EQ(datagram_within(receiver, 1000ms), "first");
            }
            EXPECT_EQ(t.write(), qb::io::ErrDatagramDropped) << "the write() that closes a refused build did not say that it was dropped";
            EXPECT_EQ(t.pendingWrite(), 0u);
            EXPECT_EQ(t.dropped_writes(), 1u);
            EXPECT_EQ(datagram_within(receiver, 200ms), "<nothing>") << "something of the refused build left";
            t.out() << std::string_view("next");
            EXPECT_EQ(t.write(), 4) << "the build after the write() that closed the refused one was refused";
            EXPECT_EQ(datagram_within(receiver, 1000ms), "next");
            EXPECT_EQ(t.dropped_writes(), 1u);
        }
    }
}

// The marks are bounded as the datagrams are, and what is counted is exact. An EMPTY queue always takes the mark of
// a build that is cut, whatever the write-buffer cap -- nothing else there calls `write()`; a queue that holds
// something takes one under the cap only, and a build that finds no room is counted at its cut. And an EMPTY
// datagram -- `out()` alone -- is a legal send, never a cut one: sent, with no octets, and not counted.
TEST(UdpDatagramOwnErrors, TheMarksOfCutBuildsAreBoundedByTheWriteCapAndAnEmptyDatagramIsNone) {
    qb::io::transport::udp receiver;
    ASSERT_NO_FATAL_FAILURE(open_receiver(receiver));
    const qb::io::endpoint to = loopback_of(receiver);
    const std::string      big(qb::io::udp::socket::MaxDatagramSize + 1u, 'x');
    const std::size_t      mark = queued_size_of(0);
    {
        SCOPED_TRACE("a cap one mark fits under, and no second");
        qb::io::transport::udp t;
        ASSERT_TRUE(t.transport().init(AF_INET));
        const qb::io::endpoint other = qb::io::endpoint().as_in("127.0.0.1", 9);
        t.set_max_write_buffer_size(mark + mark / 2);
        std::size_t builds = 0;
        for (int i = 0; i < 8; ++i) { // another destination seals: each statement is a build of its own, and is cut
            t.setDestination(i % 2 ? other : to);
            t.out() << big;
            ++builds;
            EXPECT_EQ(t.pendingWrite(), mark) << "the marks passed the write-buffer cap";
        }
        EXPECT_EQ(t.dropped_writes(), builds - 1) << "a build that found no room for its mark is counted at its cut";
        EXPECT_EQ(t.write(), qb::io::ErrDatagramDropped);
        EXPECT_EQ(t.dropped_writes(), builds);
        EXPECT_EQ(t.pendingWrite(), 0u);
    }
    {
        SCOPED_TRACE("a cap under one record: an empty queue takes its mark all the same");
        qb::io::transport::udp t;
        ASSERT_TRUE(t.transport().init(AF_INET));
        t.setDestination(to);
        t.set_max_write_buffer_size(8);
        t.out() << std::string_view("0123456789abcdef");
        EXPECT_EQ(t.pendingWrite(), mark);
        EXPECT_EQ(t.write(), qb::io::ErrDatagramDropped);
        EXPECT_EQ(t.dropped_writes(), 1u);
    }
    {
        SCOPED_TRACE("an empty datagram");
        qb::io::transport::udp t;
        ASSERT_TRUE(t.transport().init(AF_INET));
        t.setDestination(to);
        static_cast<void>(t.out());
        EXPECT_EQ(t.pendingWrite(), mark) << "out() alone queues a datagram of no octets";
        EXPECT_EQ(t.write(), 0) << "an empty datagram is sent, not dropped";
        EXPECT_EQ(t.pendingWrite(), 0u);
        EXPECT_EQ(t.dropped_writes(), 0u) << "an empty datagram was taken for the mark of a cut build";
        EXPECT_EQ(datagram_within(receiver, 1000ms), "") << "the empty datagram did not arrive";
    }
}

// The mark a cut raw build leaves takes nothing of the write cap from the answer that follows it: under a cap that
// holds one datagram of two octets and not a mark beside it, a handler whose raw build is cut and which then answers
// "ok" in an expression is answered, as in 3.3.0, where a refused build queued nothing -- the mark counted, its 128
// octets ended the object for its cap (`buffer_overflow`), the answer never left. The mark is retired and counted as
// any other.
TEST(UdpDatagramOwnErrors, AMarkTakesNothingOfTheWriteCapFromTheAnswerQueuedAfterIt) {
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    qb::io::transport::udp    peer;
    ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
    Server server;
    ASSERT_TRUE(server.transport().init());
    ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
    const std::size_t cap = queued_size_of(0) + queued_size_of(2) - 6u;
    ASSERT_GE(cap, queued_size_of(2)) << "the answer alone must fit: the case proves nothing";
    ASSERT_LT(cap, queued_size_of(0) + queued_size_of(2)) << "a mark and the answer must not fit together: the case proves nothing";
    server.set_max_write_buffer_size(cap);
    server.start();
    const qb::io::endpoint at = loopback_of(server);

    ASSERT_EQ(peer.transport().write("raw-too-long-then-ok", 20, at), 20);
    ASSERT_TRUE(pump_until([&] { return server.received.size() == 1u; }));
    EXPECT_EQ(datagram_within(peer, 1000ms), "ok") << "the answer queued behind a mark was refused for the cap";
    EXPECT_EQ(server.disconnected_events, 0u) << "the object ended, reason " << server.disconnect_reason;
    EXPECT_EQ(server.dropped_writes(), 1u) << "the build that was cut is counted once";
    EXPECT_EQ(server.pendingWrite(), 0u);

    // And the cap still holds for what leaves: an answer past it is refused as before, mark or no mark.
    server.set_max_write_buffer_size(queued_size_of(2) - 1u);
    ASSERT_EQ(peer.transport().write("raw-too-long-then-ok", 20, at), 20);
    EXPECT_TRUE(pump_until([&] { return server.disconnected_events != 0u; }, 2000ms)) << "an answer past the cap was taken";
    EXPECT_EQ(server.disconnect_reason, static_cast<int>(qb::io::async::event::disconnect_reason::buffer_overflow));
}

// An async object does not spin on a queue that holds only the mark of a raw build its handler had cut: the write
// half of that dispatch retires it -- one write, counted --, nothing is watched for it afterwards, the object goes on
// and answers its next request. And `close_after_deliver()` still ends over a mark: called by the handler that cut
// the build, the write half of its dispatch retires the mark and the object ends there; called outside a handler,
// with `ready_to_write()` -- what a raw build needs there, cut or not --, the pass that comes does. Red before by the
// counts (nothing told that a build was dropped); the spin and the ends are held by a mutant (a `write()` that does
// not retire the mark).
TEST(UdpDatagramOwnErrors, ADatagramObjectRetiresTheMarkOfARawBuildItsHandlerCutAndDoesNotSpin) {
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    qb::io::transport::udp    peer;
    ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
    Server server;
    ASSERT_TRUE(server.transport().init());
    ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
    server.start();
    const qb::io::endpoint at = loopback_of(server);

    ASSERT_EQ(peer.transport().write("raw-too-long", 12, at), 12);
    ASSERT_TRUE(pump_until([&] { return server.received.size() == 1u; }));
    EXPECT_EQ(server.writes, 1u) << "the write half of the dispatch did not retire the mark in one write";
    EXPECT_EQ(server.pendingWrite(), 0u);
    EXPECT_EQ(server.dropped_writes(), 1u);
    for (int turn = 0; turn < 32; ++turn)
        qb::io::async::run(EVRUN_NOWAIT);
    EXPECT_EQ(server.writes, 1u) << "the object writes on over a queue that held only a mark";
    EXPECT_FALSE(server.is_writing()) << "writability is watched with nothing queued";
    EXPECT_EQ(server.disconnected_events, 0u) << "a raw build that was cut ended the object";
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "something of the build that was cut left";

    ASSERT_EQ(peer.transport().write("answer", 6, at), 6);
    ASSERT_TRUE(pump_until([&] { return server.received.size() == 2u; }));
    EXPECT_EQ(datagram_within(peer, 1000ms), "answer") << "the request after a build that was cut was not answered";

    server.out() << std::string_view("HDR:") << std::string(qb::io::udp::socket::MaxDatagramSize, 'r'); // outside a handler
    EXPECT_EQ(server.pendingWrite(), queued_size_of(0));
    server.close_after_deliver();
    server.ready_to_write();
    EXPECT_TRUE(pump_until([&] { return server.disconnected_events == 1u; }, 2000ms))
        << "close_after_deliver() never ended over a queue that held only a mark";
    EXPECT_EQ(server.pendingWrite(), 0u);
    EXPECT_EQ(server.dropped_writes(), 2u);
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>");

    Server closing;
    ASSERT_TRUE(closing.transport().init());
    ASSERT_EQ(closing.transport().bind_v4(0, "127.0.0.1"), 0);
    closing.start();
    ASSERT_EQ(peer.transport().write("raw-too-long-bye", 16, loopback_of(closing)), 16);
    EXPECT_TRUE(pump_until([&] { return closing.disconnected_events == 1u; }, 2000ms))
        << "close_after_deliver() in the handler that cut its build never ended";
    EXPECT_EQ(closing.writes, 1u) << "the dispatch's write half retires the mark in one write";
    EXPECT_EQ(closing.pendingWrite(), 0u);
    EXPECT_EQ(closing.dropped_writes(), 1u);
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>");
}

#if defined(__APPLE__)
// What bounds a datagram on macOS is the socket's SEND BUFFER, small as the system gives it (9216 octets over IP):
// `publish_to()` takes anything up to `MaxDatagramSize`, and the send refuses what is longer than that buffer
// (EMSGSIZE). The datagram is dropped, COUNTED (`dropped_writes()`), `write()` answering `ErrDatagramDropped`, and the
// queue goes on; `set_buffer_size()` raises the bound -- a datagram of `MaxDatagramSize` octets leaves once the buffer
// holds it. The bound is read from the socket, never assumed. A pin: what `udp/socket.h` says of `MaxDatagramSize`.
TEST(UdpDatagramOwnErrors, ADatagramPastTheSendBufferOfMacOsIsDroppedAndCountedAndSetBufferSizeRaisesTheBound) {
    qb::io::transport::udp receiver;
    ASSERT_NO_FATAL_FAILURE(open_receiver(receiver));
    ASSERT_EQ(receiver.transport().set_buffer_size(1u << 20), 0);
    const qb::io::endpoint to = loopback_of(receiver);
    qb::io::transport::udp t;
    ASSERT_TRUE(t.transport().init(AF_INET));
    t.setDestination(to);
    const auto bound = static_cast<std::size_t>(t.transport().get_optval<int>(SOL_SOCKET, SO_SNDBUF));
    ASSERT_GT(bound, 0u);
    ASSERT_LT(bound, qb::io::udp::socket::MaxDatagramSize)
        << "this system gives a send buffer a whole datagram fits in: the case proves nothing";
    const std::string whole = pattern(qb::io::udp::socket::MaxDatagramSize);

    ASSERT_NE(t.publish_to(to, whole.data(), bound), nullptr);
    EXPECT_EQ(t.write(), static_cast<int>(bound))
        << "a datagram of the send buffer's size was refused, error " << qb::io::socket::get_last_errno();
    EXPECT_EQ(read_within(receiver, 1000ms), static_cast<int>(bound));
    receiver.in().reset();

    ASSERT_NE(t.publish_to(to, whole.data(), bound + 1), nullptr) << "the queue refuses past MaxDatagramSize alone";
    EXPECT_EQ(t.write(), qb::io::ErrDatagramDropped) << "a datagram one octet past the send buffer left, or ended the queue";
    EXPECT_EQ(qb::io::socket::get_last_errno(), EMSGSIZE);
    EXPECT_EQ(t.pendingWrite(), 0u);
    EXPECT_EQ(t.dropped_writes(), 1u) << "the datagram the send refused is not counted";
    EXPECT_EQ(read_within(receiver, 200ms), kNeverReady);

    ASSERT_EQ(t.transport().set_buffer_size(qb::io::udp::socket::MaxDatagramSize), 0);
    ASSERT_NE(t.publish_to(to, whole.data(), whole.size()), nullptr);
    EXPECT_EQ(t.write(), static_cast<int>(whole.size()))
        << "set_buffer_size() did not raise the bound, error " << qb::io::socket::get_last_errno();
    EXPECT_EQ(read_within(receiver, 1000ms), static_cast<int>(whole.size()));
    EXPECT_EQ(std::string_view(receiver.in().begin(), receiver.pendingRead()), whole);
    EXPECT_EQ(t.dropped_writes(), 1u);

    // The same from a socket CONNECTED to the receiver: EMSGSIZE is of the kind a late report is told by, so the
    // datagram is sent once more (`written_past_a_late_report()`), refused for itself again, and dropped -- once, and
    // counted once; kept there, it came back at every write and ended an async object (a mutant: the second refusal
    // keeps the head).
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(to), 0) << "errno " << errno;
    qb::io::transport::udp connected;
    connected.transport() = qb::io::udp::socket(std::move(generic));
    const auto its_bound  = static_cast<std::size_t>(connected.transport().get_optval<int>(SOL_SOCKET, SO_SNDBUF));
    ASSERT_LT(its_bound, qb::io::udp::socket::MaxDatagramSize);
    ASSERT_NE(connected.publish(whole.data(), its_bound + 1), nullptr);
    EXPECT_EQ(connected.write(), qb::io::ErrDatagramDropped) << "error " << qb::io::socket::get_last_errno();
    EXPECT_EQ(qb::io::socket::get_last_errno(), EMSGSIZE);
    EXPECT_EQ(connected.pendingWrite(), 0u) << "a datagram refused for itself twice stayed at the head";
    EXPECT_EQ(connected.dropped_writes(), 1u) << "sent twice, dropped once: counted once";
    ASSERT_NE(connected.publish("after", 5), nullptr);
    EXPECT_EQ(connected.write(), 5);
    receiver.in().reset();
    EXPECT_EQ(read_within(receiver, 1000ms), 5);
}
#endif

#ifndef _WIN32
// A late report costs no datagram that one more send carries. A CONNECTED socket -- one converted from a generic
// socket -- is answered the ICMP port unreachable of an EARLIER datagram at its next send (ECONNREFUSED), and that
// send takes nothing: the report is the earlier datagram's. "1" arrives; the peer closes; "2" is written to its closed
// port and the report comes back; the peer is back on its port; "3" is refused by the report of "2" -- and sent once
// more, at once: it arrives, and "4" after it. The report is counted (`dropped_writes()`: one, "2"). Red before: "3" was
// retired for the report and only "4" arrived. With the destination named before each message and with none (the
// peer the socket is connected to).
TEST(UdpDatagramOwnErrors, AConnectedSocketsLateReportCostsNoDatagramOneMoreSendCarries) {
    for (const bool named : {false, true}) {
        SCOPED_TRACE(named ? "the destination named" : "no destination: the connected peer");
        qb::io::transport::udp first;
        ASSERT_NO_FATAL_FAILURE(open_receiver(first));
        const qb::io::endpoint to   = loopback_of(first);
        const auto             port = first.transport().local_endpoint().port();
        qb::io::socket         generic;
        ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
        ASSERT_EQ(generic.connect(to), 0) << "errno " << errno;
        qb::io::transport::udp sender;
        sender.transport() = qb::io::udp::socket(std::move(generic));
        ASSERT_EQ(sender.transport().set_nonblocking(true), 0);
        const auto write_one = [&](char const *text) {
            if (named)
                sender.setDestination(to);
            sender.out() << std::string_view(text);
            return sender.write();
        };
        EXPECT_EQ(write_one("1"), 1);
        EXPECT_EQ(datagram_within(first, 1000ms), "1");
        first.close();
        EXPECT_EQ(write_one("2"), 1) << "a send to a closed port is taken: its report comes later";
        if (qb::io::socket::handle_read_ready(sender.transport().native_handle(), 2000ms) <= 0)
            GTEST_SKIP() << "no port unreachable came back for a closed loopback port: the case proves nothing here";
        qb::io::transport::udp back;
        ASSERT_TRUE(back.transport().init());
        ASSERT_EQ(back.transport().bind_v4(port, "127.0.0.1"), 0) << "the port the peer left was taken meanwhile, errno " << errno;
        EXPECT_EQ(write_one("3"), 1) << "the report of the datagram before it cost this one, error " << qb::io::socket::get_last_errno();
        EXPECT_EQ(sender.pendingWrite(), 0u);
        EXPECT_EQ(sender.dropped_writes(), 1u) << "the report of the datagram that was lost is not counted, or counted twice";
        EXPECT_EQ(datagram_within(back, 1000ms), "3") << "the datagram a late report answered never left";
        EXPECT_EQ(write_one("4"), 1);
        EXPECT_EQ(datagram_within(back, 1000ms), "4");
        EXPECT_EQ(sender.dropped_writes(), 1u);
    }
}

#if defined(__APPLE__)
// A late report THEN a head the system refuses for itself are two datagrams dropped, counted two. macOS answers a
// connected socket's pending report before it looks at what is sent: the send of a head past its bound
// (`net.inet.udp.maxdgram`, the send buffer's default) is answered the report of the datagram before it, ECONNREFUSED,
// and its one more send its own EMSGSIZE -- another errno, so the first refusal was the earlier datagram's and the
// head is a second one dropped (one count for the two: red before). The same errno twice stays one count, the head's
// own refusal asked twice (pinned above). Linux looks at the size and the route first: this order is not its own.
TEST(UdpDatagramOwnErrors, ALateReportThenAHeadRefusedForItselfAreTwoDatagramsDropped) {
    const auto closed = closed_port_v4();
    ASSERT_NE(closed, 0);
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(qb::io::endpoint().as_in("127.0.0.1", closed)), 0) << "errno " << errno;
    qb::io::transport::udp sender;
    sender.transport() = qb::io::udp::socket(std::move(generic));
    ASSERT_EQ(sender.transport().set_nonblocking(true), 0);
    const auto bound = static_cast<std::size_t>(sender.transport().get_optval<int>(SOL_SOCKET, SO_SNDBUF));
    ASSERT_GT(bound, 0u);
    ASSERT_LT(bound, qb::io::udp::socket::MaxDatagramSize)
        << "this system gives a send buffer a whole datagram fits in: the case proves nothing";
    const std::string too_long(bound + 1, 'h');

    ASSERT_NE(sender.publish("1", 1), nullptr);
    EXPECT_EQ(sender.write(), 1) << "a send to a closed port is taken: its report comes later";
    if (qb::io::socket::handle_read_ready(sender.transport().native_handle(), 2000ms) <= 0)
        GTEST_SKIP() << "no port unreachable came back for a closed loopback port: the case proves nothing here";
    ASSERT_NE(sender.publish(too_long.data(), too_long.size()), nullptr);
    EXPECT_EQ(sender.write(), qb::io::ErrDatagramDropped) << "error " << qb::io::socket::get_last_errno();
    EXPECT_EQ(qb::io::socket::get_last_errno(), EMSGSIZE) << "the refusal reported is not the head's own";
    EXPECT_EQ(sender.pendingWrite(), 0u);
    EXPECT_EQ(sender.dropped_writes(), 2u) << "the datagram a report told lost and the head refused for itself are two datagrams";
}
#endif

// Nothing spins when the peer is gone for good: a datagram written to its closed port may be answered the report of
// one before it, and is then sent once more -- ONE `write()` a datagram empties the queue and answers its octets, and
// each report a send met is counted: at least as many as were seen pending before a send, at most one a send after
// the first. How many reports come back is the system's (measured, macOS 27: none for the datagram sent right after a
// report was consumed, so one send in two meets one; Linux reports each).
TEST(UdpDatagramOwnErrors, AConnectedSocketWhosePeerIsGoneForGoodWritesEachDatagramInOneCall) {
    const auto closed = closed_port_v4();
    ASSERT_NE(closed, 0);
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(qb::io::endpoint().as_in("127.0.0.1", closed)), 0) << "errno " << errno;
    qb::io::transport::udp sender;
    sender.transport() = qb::io::udp::socket(std::move(generic));
    ASSERT_EQ(sender.transport().set_nonblocking(true), 0);
    constexpr std::size_t datagrams = 8;
    std::size_t           met       = 0; // the sends made with a report seen pending
    for (std::size_t i = 0; i < datagrams; ++i) {
        if (i != 0 && qb::io::socket::handle_read_ready(sender.transport().native_handle(), 300ms) > 0)
            ++met;
        sender.out() << std::string_view("x");
        EXPECT_EQ(sender.write(), 1) << "the datagram was not sent, error " << qb::io::socket::get_last_errno();
        ASSERT_EQ(sender.pendingWrite(), 0u) << "a datagram stayed queued for a peer that is gone: the caller's loop would spin on it";
    }
    if (met == 0)
        GTEST_SKIP() << "no port unreachable came back for a closed loopback port: the case proves nothing here";
    EXPECT_GE(sender.dropped_writes(), met) << "a report a send met is not counted";
    EXPECT_LE(sender.dropped_writes(), datagrams - 1) << "a report was counted more than once";
}
#endif

// A read that delivers a datagram seals the datagram under construction: the answer to it begins one of its own, even
// to the same peer -- the second answer went into the first's record, both sent as one datagram (through the raw
// transport: red with no seal, on Linux and on Windows; a mutant holds it).
TEST(UdpDatagramOwnErrors, ARawTransportsReadSealsTheDatagramAnEarlierAnswerBegan) {
    qb::io::transport::udp t;
    ASSERT_NO_FATAL_FAILURE(open_receiver(t));
    qb::io::udp::socket peer;
    ASSERT_EQ(peer.bind_v4(0, "127.0.0.1"), 0);
    const qb::io::endpoint t_at = loopback_of(t);
    for (char const *answer : {"a", "b"}) {
        ASSERT_EQ(peer.write("q", 1, t_at), 1);
        ASSERT_EQ(read_within(t), 1) << "the transport read nothing";
        t.in().reset();
        t.out() << std::string_view(answer); // its destination: the sender of what was read
    }
    EXPECT_EQ(t.pendingWrite(), 2 * queued_size_of(1)) << "the second answer went into the datagram of the first";
    EXPECT_EQ(t.write(), 1);
    EXPECT_EQ(t.write(), 1);
    char             octets[8] = {};
    qb::io::endpoint from;
    for (char const *answer : {"a", "b"}) {
        ASSERT_GT(qb::io::socket::handle_read_ready(peer.native_handle(), 1000ms), 0) << "the answer \"" << answer << "\" never came";
        EXPECT_EQ(peer.read(octets, sizeof(octets), from), 1);
        EXPECT_EQ(octets[0], answer[0]);
    }
}

// A handler that disconnects its server and THEN publishes: the publish is refused -- nothing is appended once the
// object is ending (Huly QB-292) --, and nothing leaves for it. `io<>::publish()` returned `out()` for the refusal,
// which began a record with no payload; the dispatch found output queued, wrote it before it ended the object, and the
// sender received an EMPTY datagram. Red there, on Linux and on Windows (a mutant holds it).
TEST(UdpDatagramOwnErrors, WhatAHandlerPublishesAfterItDisconnectedItsServerNeverLeaves) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        const qb::io::endpoint to = qb::io::endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());

        ASSERT_EQ(peer.transport().write("leave", 5, to), 5);
        ASSERT_TRUE(pump_until([&] { return server.disconnected_events > 0; })) << "the server never ended";
        EXPECT_EQ(server.received, std::vector<std::string>{"leave"});
        EXPECT_EQ(server.disconnect_reason, static_cast<int>(qb::io::async::event::disconnect_reason::user_initiated));
        EXPECT_EQ(server.pendingWrite(), 0u) << "what the handler published after it had disconnected stayed queued";
        EXPECT_EQ(server.writes, 0u) << "the dispatch that ended the server wrote: it had nothing to write";
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>")
            << "the sender received a datagram for what the handler published after it had disconnected";
    }
    qb::io::async::listener::current.clear();
}

// What is published to a server that is ending, then to one that has ended, queues nothing: started again, it sends
// nothing of it. The record `io<>::publish()` began for the refusal stayed queued, and left -- an EMPTY datagram --
// when the object was started again. Red there, on Linux and on Windows (a mutant holds it). The
// builder's admission refuses it (a mutant), and `publish()` with no operand on the ending object too (another);
// `publish() << x` on it is red where a chained operand passes no admission, on Linux and on Windows.
TEST(UdpDatagramOwnErrors, AServerThatEndsQueuesNothingForWhatIsPublishedToIt) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        an_object_that_ends_queues_nothing_for_what_is_published_to_it<Server, qb::io::async::io<Server>>(server, peer);
    }
    qb::io::async::listener::current.clear();
}

// The same for a write-only object (red as above; a mutant, and the admission's two).
TEST(UdpDatagramOwnErrors, AnOutputOnlyObjectThatEndsQueuesNothingForWhatIsPublishedToIt) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        an_object_that_ends_queues_nothing_for_what_is_published_to_it<OutputOnly, qb::io::async::output<OutputOnly>>(writer, peer);
    }
    qb::io::async::listener::current.clear();
}

// The publish that finds a server's queue at its write-buffer cap ends the server (`buffer_overflow`) and queues
// nothing. `io<>::publish()` returned `out()` for that refusal too: a record with no payload, queued PAST the cap,
// which left behind what was queued before it once the object was started again. Red there, on Linux and on
// Windows (a mutant; and one of the builder's admission).
TEST(UdpDatagramOwnErrors, AServerAtItsWriteCapQueuesNothingForThePublishThatEndsIt) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(loopback_of(peer));
        an_object_at_its_cap_queues_nothing_for_the_publish_that_ends_it<Server, qb::io::async::io<Server>>(server, peer);
    }
    qb::io::async::listener::current.clear();
}

// The same for a write-only object (red as above; a mutant, and the admission's).
TEST(UdpDatagramOwnErrors, AnOutputOnlyObjectAtItsWriteCapQueuesNothingForThePublishThatEndsIt) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(loopback_of(peer));
        an_object_at_its_cap_queues_nothing_for_the_publish_that_ends_it<OutputOnly, qb::io::async::output<OutputOnly>>(writer, peer);
    }
    qb::io::async::listener::current.clear();
}

/// How a transport's queue is emptied with a datagram under construction in it.
enum class emptied_by {
    its_close,        ///< `transport::udp::close()`
    the_bases_close,  ///< `stream<udp::socket>::close()`, reached through the base type: not virtual, the same queue
    the_bases_buffer, ///< `stream<udp::socket>::out().reset()`: the raw buffer that the transport's `out()` hides
};

/// A datagram that was being built (`out() << x`, not yet written) when its transport's queue is emptied goes with the
/// queue, and so does its place in it: the next `out() << x` -- no `setDestination()` in between: a destination set
/// once -- begins a datagram of its own. The transport kept the place: the append took what lay there in the emptied
/// buffer for its record. Six shapes of what was pending and of what comes next, each in a call of its own and under
/// its own trace -- past its first failure a shape's transport is the corrupt one, and the shape ends there:
///   - "abc": the padding of that record was released from an EMPTY queue, whose end moved before its beginning, and
///     the append threw `std::bad_alloc`;
///   - "abcdefgh", nothing appended (`out()` alone), and "abcdefgh" behind a datagram queued before it: no padding to
///     release -- the octet went to the front of the buffer and the queue held eight octets, no record;
///   - "abc", and the next append through a PROXY kept from before the queue was emptied: no `out()` is named, the
///     proxy's own test of the place is the only one made (a mutant holds it);
///   - "abcdefgh", and `out()` ALONE named next: it begins a datagram, of no octets, which `write()` sends -- believing
///     the place, it began none (a mutant holds it).
inline void
a_datagram_begun_goes_with_the_queue_emptied(const emptied_by how, qb::io::transport::udp &receiver) {
    using base                 = qb::io::stream<qb::io::udp::socket>;
    const qb::io::endpoint to  = loopback_of(receiver);
    const std::size_t      one = queued_size_of(1), none = queued_size_of(0);
    ASSERT_NE(one, 0u);
    ASSERT_NE(none, 0u);

    enum class then { out_and_an_append, an_append_through_a_kept_proxy, out_alone };
    struct shape {
        std::string_view what;
        bool             queued_before; // a datagram queued before the one that is begun
        std::string_view begun;         // what was appended to the one begun: nothing is `out()` alone
        then             next;          // what is done once the queue is emptied
    };
    const auto emptied_then_used = [&](shape const &pending) {
        SCOPED_TRACE(pending.what);
        qb::io::transport::udp t;
        ASSERT_TRUE(t.transport().init(AF_INET));
        t.setDestination(to);
        if (pending.queued_before) {
            ASSERT_NE(t.publish_to(to, "first", 5), nullptr);
        }
        auto &kept = t.out();
        if (!pending.begun.empty())
            kept << pending.begun;
        ASSERT_NE(t.pendingWrite(), 0u);

        if (how == emptied_by::its_close)
            t.close();
        else if (how == emptied_by::the_bases_close)
            static_cast<base &>(t).close();
        else
            static_cast<base &>(t).out().reset();
        ASSERT_EQ(t.pendingWrite(), 0u);
        if (how != emptied_by::the_bases_buffer) {
            ASSERT_FALSE(t.transport().is_open());
            ASSERT_TRUE(t.transport().init(AF_INET));
        }

        if (pending.next == then::out_alone) {
            static_cast<void>(t.out());
            ASSERT_EQ(t.pendingWrite(), none) << "out() began no datagram in the emptied queue: it believed the place of "
                                                 "the one that had gone with the queue";
            EXPECT_EQ(t.write(), 0);
            EXPECT_EQ(t.pendingWrite(), 0u);
            EXPECT_EQ(t.dropped_writes(), 0u);
            EXPECT_EQ(datagram_within(receiver, 1000ms), "") << "the datagram out() begins, of no octets";
            EXPECT_EQ(datagram_within(receiver, 200ms), "<nothing>") << "a datagram the queue had dropped was sent";
            return;
        }
        if (pending.next == then::an_append_through_a_kept_proxy) {
            ASSERT_NO_THROW(kept << "x") << "the first append to the emptied queue, through a proxy kept from before, threw";
        } else {
            ASSERT_NO_THROW(t.out() << "x") << "the first append to the emptied queue threw";
        }
        ASSERT_EQ(t.pendingWrite(), one) << "the queue does not hold ONE datagram of one octet: the place of the one "
                                            "that was being built when the queue was emptied outlived the queue";
        EXPECT_EQ(t.write(), 1);
        EXPECT_EQ(t.pendingWrite(), 0u);
        EXPECT_EQ(t.dropped_writes(), 0u);
        EXPECT_EQ(datagram_within(receiver, 1000ms), "x");
        EXPECT_EQ(datagram_within(receiver, 200ms), "<nothing>") << "a datagram the queue had dropped was sent";
    };
    const shape shapes[] = {
        {"\"abc\" was being built", false, "abc", then::out_and_an_append},
        {"\"abcdefgh\" was being built", false, "abcdefgh", then::out_and_an_append},
        {"a datagram was begun, nothing appended", false, "", then::out_and_an_append},
        {"\"abcdefgh\" was being built behind a queued datagram", true, "abcdefgh", then::out_and_an_append},
        {"\"abc\" was being built, and the next append goes through a proxy kept from before", false, "abc",
         then::an_append_through_a_kept_proxy},
        {"\"abcdefgh\" was being built, and out() alone is named next", false, "abcdefgh", then::out_alone},
    };
    for (shape const &pending : shapes)
        emptied_then_used(pending);
}

// A datagram that was being built when its transport is CLOSED (`transport::udp::close()`) goes with the queue. The
// first four shapes are red under their own traces, on Linux and on Windows, where `stream::close()` empties the
// queue and the transport believes the place it kept, whatever the queue holds. A place is believed
// only while a record fits there in the queue, and no close has to forget it: the six shapes are held by the mutant
// of that test.
TEST(UdpDatagramOwnErrors, ADatagramBegunWhenItsTransportIsClosedIsForgottenWithItsQueue) {
    qb::io::transport::udp receiver;
    ASSERT_NO_FATAL_FAILURE(open_receiver(receiver));
    a_datagram_begun_goes_with_the_queue_emptied(emptied_by::its_close, receiver);
}

// The same when the queue is emptied through the BASE type, which knows nothing of that place: `stream::close()` is
// not virtual, and `stream<udp::socket>::out()` is the raw buffer. A `close()` that forgets the place is not on
// either path: the six shapes are red with it alone, each way, on Linux and on Windows (three mutants).
TEST(UdpDatagramOwnErrors, ADatagramBegunWhenItsQueueIsEmptiedThroughTheBaseTypeIsForgottenWithIt) {
    qb::io::transport::udp receiver;
    ASSERT_NO_FATAL_FAILURE(open_receiver(receiver));
    {
        SCOPED_TRACE("emptied by the base's close()");
        a_datagram_begun_goes_with_the_queue_emptied(emptied_by::the_bases_close, receiver);
    }
    {
        SCOPED_TRACE("emptied by the base's raw buffer, reset");
        a_datagram_begun_goes_with_the_queue_emptied(emptied_by::the_bases_buffer, receiver);
    }
}

// The same through an async object, by its public calls: a client whose destination is set once ends with a datagram
// still queued, is closed (`close()`: the queue dropped), opened again, started, and publishes. Red where the place
// kept is believed whatever the queue holds, on Linux and on Windows: eight octets queued and no record, where one
// datagram of one octet is. Held by the test of the place that `out()` and the proxy both make (a mutant).
TEST(UdpDatagramOwnErrors, AClientClosedWithADatagramBegunPublishesAWholeOneOnceOpenedAgain) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        const std::size_t one = queued_size_of(1);
        ASSERT_NE(one, 0u);

        Client client;
        ASSERT_TRUE(client.transport().init(AF_INET));
        client.setDestination(loopback_of(peer));
        client.start();
        client << std::string_view("abcdefgh");
        ASSERT_NE(client.pendingWrite(), 0u);
        client.end_now();
        ASSERT_EQ(client.disconnected_events, 1u);
        client.close();
        ASSERT_EQ(client.pendingWrite(), 0u);

        ASSERT_TRUE(client.transport().init(AF_INET));
        client.start();
        ASSERT_NO_THROW(client << std::string_view("x")) << "the first publish of the client opened again threw";
        ASSERT_EQ(client.pendingWrite(), one) << "the queue does not hold one datagram of one octet";
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 1; }));
        EXPECT_EQ(client.disconnected_events, 1u) << "the client ended";
        EXPECT_EQ(client.dropped_writes(), 0u);
        EXPECT_EQ(datagram_within(peer, 1000ms), "x");
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "the datagram the close had dropped was sent";
    }
    qb::io::async::listener::current.clear();
}

// A datagram object that ended ITSELF keeps its socket (`detail::keep_descriptor`), and keeps it AS IT IS: started
// again on it, the object sends and reads. 3.3's teardown shut that socket down for sending, as it shuts a stream's down
// to tell the peer the stream is over -- which tells nobody anything for a datagram socket, and leaves the socket the
// object keeps unable to send: a socket CONNECTED to its peer takes the shutdown (the cases below), and Linux marks an
// unconnected one shut down for sending while the call answers ENOTCONN (inet_shutdown(), read: this case was red on
// the six Linux rows of the lane, 3.3's teardown composed with the rest of 3.4's: its first write ended it, EPIPE -- as
// it does again on the 3.4 tree, where EPIPE is the socket's, connected or not). macOS refuses the call on an unconnected
// socket (ENOTCONN, measured) and leaves it as it was: green there before.
// Winsock takes it, by reading MSDN (not run). So an object -- ended by `disconnect()`, or by a queue past its cap --
// that was started again read what it was sent and sent nothing, ending again at its first write; every case above
// opens the socket anew before it starts the object again (`open_again()`). Here it is not: the SAME socket -- where it
// is bound, its IP_TTL set before the end, its inode where the system gives one (`identity_of()`: a socket opened anew
// under the same number, even bound again to the same port, has another)
// --, a client with a destination set.
TEST(UdpDatagramOwnErrors, AClientThatEndedItselfSendsAgainOnTheSocketItKept) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));

        Client client;
        ASSERT_TRUE(client.transport().init(AF_INET));
        client.setDestination(loopback_of(peer));
        client.start();
        client << std::string_view("before");
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 0; }));
        ASSERT_EQ(datagram_within(peer, 1000ms), "before");
        ASSERT_NO_FATAL_FAILURE(mark_as_kept(client.transport().native_handle()));
        const auto            kept = client.transport().native_handle();
        const socket_identity same = identity_of(client);
        ASSERT_EQ(same.ttl, kKeptTtl) << "the socket was not marked: the case tests nothing";
        ASSERT_EQ(where_it_came_from(peer), same.where) << "the datagram was read from another socket than the client's";

        client.disconnect();
        ASSERT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 1000ms)) << "the client never ended";
        ASSERT_EQ(client.transport().native_handle(), kept) << "the object did not keep its socket: the case tests nothing";
        ASSERT_EQ(identity_of(client), same) << "the object's socket is another one, under the descriptor number it had";

        client.start();
        client << std::string_view("again");
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 1; }));
        EXPECT_EQ(client.disconnected_events, 1u) << "started again on the socket it kept, the object ended at its first write";
        EXPECT_EQ(client.dropped_writes(), 0u)
            << "the socket the object kept refused its sends, each dropped and counted: shut down for sending, as 3.3 left it";
        EXPECT_EQ(datagram_within(peer, 1000ms), "again") << "the object sends nothing on the socket it kept";
        EXPECT_EQ(where_it_came_from(peer), same.where) << "the datagram left from another socket than the one the object kept";
        EXPECT_EQ(identity_of(client), same) << "started again, the object's socket is another one";
        ASSERT_NO_FATAL_FAILURE(reads_its_peers_answer(client, peer));
    }
    qb::io::async::listener::current.clear();
}

// The same on a socket CONNECTED to its peer, whose shutdown every system measured takes: red on macOS with the fix
// undone, and on the six Linux rows of the lane with 3.3's teardown (the client ended again at its first write, EPIPE
// on a connected socket being the socket's, nothing received).
TEST(UdpDatagramOwnErrors, AConnectedClientThatEndedItselfSendsAgainOnTheSocketItKept) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        qb::io::socket generic;
        ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
        ASSERT_EQ(generic.connect(loopback_of(peer)), 0);

        Client client;
        client.transport() = qb::io::udp::socket(std::move(generic));
        client.start();
        client << std::string_view("before"); // no destination set: the connected peer
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 0; }));
        ASSERT_EQ(datagram_within(peer, 1000ms), "before");
        ASSERT_NO_FATAL_FAILURE(mark_as_kept(client.transport().native_handle()));
        const auto            kept = client.transport().native_handle();
        const socket_identity same = identity_of(client);
        ASSERT_EQ(same.ttl, kKeptTtl) << "the socket was not marked: the case tests nothing";
        ASSERT_EQ(where_it_came_from(peer), same.where) << "the datagram was read from another socket than the client's";

        client.disconnect();
        ASSERT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 1000ms)) << "the client never ended";
        ASSERT_EQ(client.transport().native_handle(), kept) << "the object did not keep its socket: the case tests nothing";
        ASSERT_EQ(identity_of(client), same) << "the object's socket is another one, under the descriptor number it had";

        client.start();
        client << std::string_view("again");
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 1; }));
        EXPECT_EQ(client.disconnected_events, 1u) << "started again on the socket it kept, the object ended at its first write";
        EXPECT_EQ(client.dropped_writes(), 0u)
            << "the socket the object kept refused its sends, each dropped and counted: shut down for sending, as 3.3 left it";
        EXPECT_EQ(datagram_within(peer, 1000ms), "again") << "the object sends nothing on the socket it kept";
        EXPECT_EQ(where_it_came_from(peer), same.where) << "the datagram left from another socket than the one the object kept";
        EXPECT_EQ(identity_of(client), same) << "started again, the object's socket is another one";
        ASSERT_NO_FATAL_FAILURE(reads_its_peers_answer(client, peer));
    }
    qb::io::async::listener::current.clear();
}

// The other way a datagram object ends ITSELF: a publish its queue has no room for (`buffer_overflow`, Huly QB-1284;
// what was queued before it is kept). Started again on the socket it kept, the object sends what it had queued: with the
// fix undone the socket, connected to its peer, had taken the shutdown, and the first datagram's write ended the object
// a second time, nothing sent (red on macOS). Every case above of a queue past its cap opens the socket anew before it
// starts the object again.
TEST(UdpDatagramOwnErrors, AConnectedClientEndedByItsQueuesCapSendsWhatItQueuedOnTheSocketItKept) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        qb::io::socket generic;
        ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
        ASSERT_EQ(generic.connect(loopback_of(peer)), 0);

        Client client;
        client.transport() = qb::io::udp::socket(std::move(generic));
        client.start();
        ASSERT_NO_FATAL_FAILURE(mark_as_kept(client.transport().native_handle()));
        const auto            kept = client.transport().native_handle();
        const socket_identity same = identity_of(client);
        ASSERT_EQ(same.ttl, kKeptTtl) << "the socket was not marked: the case tests nothing";
        const std::size_t one = queued_size_of(8);
        ASSERT_NE(one, 0u);
        client.set_max_write_buffer_size(2 * one + 8); // two datagrams of eight octets and eight octets more: no third
        client << std::string_view("12345678");
        client << std::string_view("87654321");
        ASSERT_EQ(client.pendingWrite(), 2 * one) << "the two datagrams are not both queued: the case tests nothing";
        client << std::string_view("late"); // no room for it: the object ends
        ASSERT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 1000ms)) << "the client never ended";
        using qb::io::async::event::disconnect_reason;
        ASSERT_EQ(client.disconnection_reason(), static_cast<int>(disconnect_reason::buffer_overflow));
        ASSERT_EQ(client.pendingWrite(), 2 * one) << "what was queued before the refusal is not kept";
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram left as the object ended";
        ASSERT_EQ(client.transport().native_handle(), kept) << "the object did not keep its socket: the case tests nothing";
        ASSERT_EQ(identity_of(client), same) << "the object's socket is another one, under the descriptor number it had";

        client.start();
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 1; }));
        EXPECT_EQ(client.disconnected_events, 1u) << "started again on the socket it kept, the object ended at its first write";
        EXPECT_EQ(client.dropped_writes(), 0u)
            << "the socket the object kept refused its sends, each dropped and counted: shut down for sending, as 3.3 left it";
        EXPECT_EQ(datagram_within(peer, 1000ms), "12345678") << "what the object had queued never left the socket it kept";
        EXPECT_EQ(where_it_came_from(peer), same.where) << "the datagram left from another socket than the one the object kept";
        EXPECT_EQ(identity_of(client), same) << "started again, the object's socket is another one";
        EXPECT_EQ(datagram_within(peer, 1000ms), "87654321");
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "something of the refused publish left";
        ASSERT_NO_FATAL_FAILURE(reads_its_peers_answer(client, peer));
    }
    qb::io::async::listener::current.clear();
}

// A write-only object -- `output<>`, whose `dispose()` ends its transport by a path of its own --, over a socket
// connected to its peer, ended by `disconnect()`: started again on the socket it kept, it sends from it (red on macOS
// with the fix undone: the object ended again at its first write), and the socket, nothing sent to it, reports nothing
// to read (a keep that shut it for receiving: macOS reports an end of file there).
TEST(UdpDatagramOwnErrors, AConnectedWriteOnlyObjectThatEndedItselfSendsAgainOnTheSocketItKept) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        qb::io::socket generic;
        ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
        ASSERT_EQ(generic.connect(loopback_of(peer)), 0);

        OutputOnly writer;
        writer.transport() = qb::io::udp::socket(std::move(generic));
        writer.start();
        writer << std::string_view("before");
        EXPECT_TRUE(pump_until([&] { return writer.pendingWrite() == 0u || writer.disconnected_events > 0; }));
        ASSERT_EQ(datagram_within(peer, 1000ms), "before");
        ASSERT_NO_FATAL_FAILURE(mark_as_kept(writer.transport().native_handle()));
        const auto            kept = writer.transport().native_handle();
        const socket_identity same = identity_of(writer);
        ASSERT_EQ(same.ttl, kKeptTtl) << "the socket was not marked: the case tests nothing";

        writer.disconnect();
        ASSERT_TRUE(pump_until([&] { return writer.disconnected_events > 0; }, 1000ms)) << "the object never ended";
        ASSERT_EQ(writer.transport().native_handle(), kept) << "the object did not keep its socket: the case tests nothing";
        ASSERT_EQ(identity_of(writer), same) << "the object's socket is another one, under the descriptor number it had";

        writer.start();
        writer << std::string_view("again");
        EXPECT_TRUE(pump_until([&] { return writer.pendingWrite() == 0u || writer.disconnected_events > 1; }));
        EXPECT_EQ(writer.disconnected_events, 1u) << "started again on the socket it kept, the object ended at its first write";
        EXPECT_EQ(writer.dropped_writes(), 0u)
            << "the socket the object kept refused its sends, each dropped and counted: shut down for sending, as 3.3 left it";
        EXPECT_EQ(datagram_within(peer, 1000ms), "again") << "the object sends nothing on the socket it kept";
        EXPECT_EQ(where_it_came_from(peer), same.where) << "the datagram left from another socket than the one the object kept";
        EXPECT_EQ(identity_of(writer), same) << "started again, the object's socket is another one";
        EXPECT_EQ(readable_now(kept), 0) << "nothing was sent to the socket the object kept, and it reports a read: shut for receiving";
    }
    qb::io::async::listener::current.clear();
}

// A read-only object -- `input<>`, whose `dispose()` ends its transport by a path of its own --, over a socket
// connected to its peer, ended by `disconnect()`: started again on the socket it kept, it reads there; and the socket,
// its own, sends -- what an application's read-only object writes through its transport. The object never writes
// itself, so only that write tells: red on macOS with the fix undone, at the write (EPIPE: an error that ended a
// datagram object then, one datagram's own since -- that datagram dropped).
TEST(UdpDatagramOwnErrors, AConnectedReadOnlyObjectThatEndedItselfKeepsItsSocketAsItIs) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        qb::io::socket generic;
        ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
        ASSERT_EQ(generic.connect(loopback_of(peer)), 0);

        InputOnly reader;
        reader.transport() = qb::io::udp::socket(std::move(generic));
        reader.start();
        auto &transport = static_cast<qb::io::transport::udp &>(reader);
        ASSERT_NE(transport.publish("before", 6), nullptr); // no destination set: the connected peer
        ASSERT_EQ(transport.write(), 6) << "error " << qb::io::socket::get_last_errno();
        ASSERT_EQ(datagram_within(peer, 1000ms), "before");
        ASSERT_NO_FATAL_FAILURE(mark_as_kept(reader.transport().native_handle()));
        const auto            kept = reader.transport().native_handle();
        const socket_identity same = identity_of(reader);
        ASSERT_EQ(same.ttl, kKeptTtl) << "the socket was not marked: the case tests nothing";
        ASSERT_EQ(where_it_came_from(peer), same.where) << "the datagram was read from another socket than the object's";

        reader.disconnect();
        ASSERT_TRUE(pump_until([&] { return reader.disconnected_events > 0; }, 1000ms)) << "the object never ended";
        ASSERT_EQ(reader.transport().native_handle(), kept) << "the object did not keep its socket: the case tests nothing";
        ASSERT_EQ(identity_of(reader), same) << "the object's socket is another one, under the descriptor number it had";

        reader.start();
        ASSERT_NE(transport.publish("again", 5), nullptr);
        EXPECT_EQ(transport.write(), 5) << "the socket the object kept refused a send -- shut down for sending, as 3.3 left it --, error "
                                        << qb::io::socket::get_last_errno();
        EXPECT_EQ(datagram_within(peer, 1000ms), "again") << "the socket the object kept sends nothing";
        EXPECT_EQ(where_it_came_from(peer), same.where) << "the datagram left from another socket than the one the object kept";
        EXPECT_EQ(identity_of(reader), same) << "started again, the object's socket is another one";
        ASSERT_NO_FATAL_FAILURE(reads_its_peers_answer(reader, peer));
    }
    qb::io::async::listener::current.clear();
}

#if !defined(_WIN32) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// The same defect over AF_UNIX: a `transport::udp` over a datagram socket of that family, bound to a path of its own and
// connected to its peer's. XNU takes the shutdown of a connected one (red on macOS with the fix undone); Linux takes it
// of any one and answers 0 (unix_shutdown(): read, not run).
TEST(UdpDatagramOwnErrors, AnAfUnixClientThatEndedItselfSendsAgainOnTheSocketItKept) {
    const unix_path        peer_path{"kept-peer"};
    const unix_path        own_path{"kept-own"};
    qb::io::transport::udp peer;
    ASSERT_TRUE(peer.transport().init(AF_UNIX));
    ASSERT_EQ(peer.transport().bind(peer_path.endpoint()), 0) << "errno " << errno;
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.bind(own_path.endpoint()), 0) << "errno " << errno;
    ASSERT_EQ(generic.connect(peer_path.endpoint()), 0) << "errno " << errno;
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        Client client;
        client.transport() = qb::io::udp::socket(std::move(generic));
        client.start();
        client << std::string_view("before"); // no destination set: the connected peer
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 0; }));
        ASSERT_EQ(datagram_within(peer, 1000ms), "before");
        const auto            kept = client.transport().native_handle();
        const socket_identity same = identity_of(client);
        ASSERT_EQ(same.where, own_path.path) << "the client's socket is not bound where the case bound it";
        ASSERT_NE(same.inode, 0u) << "the system gives this socket no inode: the case tells it by its path alone";
        ASSERT_EQ(where_it_came_from(peer), same.where) << "the datagram was read from another socket than the client's";

        client.disconnect();
        ASSERT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 1000ms)) << "the client never ended";
        ASSERT_EQ(client.transport().native_handle(), kept) << "the object did not keep its socket: the case tests nothing";
        ASSERT_EQ(identity_of(client), same) << "the object's socket is another one, under the descriptor number it had";

        client.start();
        client << std::string_view("again");
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 1; }));
        EXPECT_EQ(client.disconnected_events, 1u) << "started again on the socket it kept, the object ended at its first write";
        EXPECT_EQ(client.dropped_writes(), 0u)
            << "the socket the object kept refused its sends, each dropped and counted: shut down for sending, as 3.3 left it";
        EXPECT_EQ(datagram_within(peer, 1000ms), "again") << "the object sends nothing on the socket it kept";
        EXPECT_EQ(where_it_came_from(peer), same.where) << "the datagram left from another socket than the one the object kept";
        EXPECT_EQ(identity_of(client), same) << "started again, the object's socket is another one";
        ASSERT_NO_FATAL_FAILURE(reads_its_peers_answer(client, peer));
    }
}
#endif

// `detail::end_transport()` keeps a datagram socket AS IT IS whether or not its type can give its descriptor away.
// An object hands it its `transport()` -- the SOCKET -- with the bound `close_bound()` gives a datagram
// object that ended itself (`keep_descriptor`); the keep was tested inside the branch of a socket that shows
// `release_handle()`, and one that shows none took the branch after it, a stream's: shut down for sending and kept. What
// this case holds is that call alone, on a socket connected to its peer: the socket is left as it was -- it reports
// nothing to read, and it sends (red at the send before the keep was moved, on macOS: EPIPE). No object is started
// again here: the cases above do that.
TEST(UdpDatagramOwnErrors, ADatagramSocketThatCannotGiveItsDescriptorAwayIsKeptAsItIs) {
    namespace detail = qb::io::async::detail;
    static_assert(!gives_its_descriptor_away<SocketWithoutRelease>, "a socket type that cannot give its descriptor away");
    static_assert(gives_its_descriptor_away<qb::io::udp::socket>, "the concept reads what udp::socket shows");

    qb::io::transport::udp peer;
    ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(loopback_of(peer)), 0);
    SocketWithoutRelease kept{qb::io::udp::socket(std::move(generic))};
    const auto           handle = kept.native_handle();
    ASSERT_NE(handle, qb::io::invalid_socket);

    detail::end_transport(kept, false, true, detail::keep_descriptor); // a datagram object's dispose(), when it ended itself
    ASSERT_EQ(kept.native_handle(), handle) << "the socket was closed: the case tests nothing";
    EXPECT_EQ(readable_now(handle), 0) << "nothing was sent to the socket kept, and it reports a read: shut for receiving";
    EXPECT_EQ(qb::io::socket::send(handle, "x", 1), 1)
        << "the socket kept refused a send -- shut down for sending --, error " << qb::io::socket::get_last_errno();
    EXPECT_EQ(datagram_within(peer, 1000ms), "x");
}

// EPIPE (WSAESHUTDOWN) on a socket CONNECTED to its peer is the socket's, never one datagram's:
// its one peer refuses for good -- on Linux an AF_UNIX peer that shut its receiving side --, or the application shut it
// down for sending, and every send is refused there. The object ends, as in 3.3 (red while EPIPE was one datagram's on
// every socket: each send dropped and counted, the object going on for ever). Here the application shuts it: the
// object ends at its first send, EPIPE (WSAESHUTDOWN on Windows, MSDN, read; not run), nothing sent. Under the poll
// backend on macOS it reaches that send only since a read that would block serves the writability its event carries
// (poll(2) answers POLLHUP alone there: before, nothing was written and the loop came back for ever).
TEST(UdpDatagramOwnErrors, AConnectedObjectWhoseSocketTheApplicationShutForSendingEnds) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        qb::io::socket generic;
        ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
        ASSERT_EQ(generic.connect(loopback_of(peer)), 0);

        Client client;
        client.transport() = qb::io::udp::socket(std::move(generic));
        client.start();
        client << std::string_view("before"); // no destination set: the connected peer
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 0; }));
        ASSERT_EQ(datagram_within(peer, 1000ms), "before");

        ASSERT_EQ(::shutdown(client.transport().native_handle(), QB_SD_SEND), 0) << "error " << qb::io::socket::get_last_errno();
        client << std::string_view("refused");
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 2000ms))
            << "the object never ended: a send its connected socket refuses for good was dropped, error " << client.system_error()
            << ", dropped " << client.dropped_writes();
        EXPECT_EQ(client.disconnected_events, 1u);
#ifdef _WIN32
        EXPECT_EQ(client.system_error(), WSAESHUTDOWN);
#else
        EXPECT_EQ(client.system_error(), EPIPE);
#endif
        EXPECT_EQ(client.dropped_writes(), 0u) << "the send its connected socket refused for good was dropped as one datagram's";
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram left a socket shut down for sending";
    }
    qb::io::async::listener::current.clear();
}

#ifndef _WIN32
// The same shutdown on a socket that is NOT connected ends the object too: EPIPE is the socket
// shut down for sending, which nothing lifts, on every IP socket -- an AF_UNIX destination's own refusal answers it on
// Linux alone, and only for a datagram NAMED to such a destination (the next cases). Fatal to a connected socket
// alone, EPIPE dropped every such send, never told (red: 0 ends, 2 dropped). The socket is connected, shut down
// for sending, then disconnected (connect() to AF_UNSPEC): macOS answers that call EAFNOSUPPORT and disconnects all the
// same, after which a send named to the peer answers EPIPE (measured); Linux keeps the shutdown through it
// (__udp_disconnect(); measured on Linux 7.0: 0, then getpeername() ENOTCONN, the send EPIPE) -- and marks an
// unconnected socket shut down for sending too, while the call answers ENOTCONN (measured), which macOS refuses.
TEST(UdpDatagramOwnErrors, AnUnconnectedObjectWhoseSocketTheApplicationShutForSendingEnds) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));

        Client client;
        ASSERT_TRUE(client.transport().init(AF_INET));
        client.setDestination(loopback_of(peer));
        client.start();
        client << std::string_view("before");
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 0; }));
        ASSERT_EQ(datagram_within(peer, 1000ms), "before");

        const auto handle = client.transport().native_handle();
        const auto to     = loopback_of(peer);
        ASSERT_EQ(::connect(handle, &to.sa_, to.len()), 0) << "errno " << errno;
        ASSERT_EQ(::shutdown(handle, SHUT_WR), 0) << "errno " << errno;
        sockaddr unspec{};
        unspec.sa_family = AF_UNSPEC;
        static_cast<void>(::connect(handle, &unspec, sizeof(unspec)));
        ASSERT_FALSE(qb::io::socket::peer_endpoint(handle)) << "the socket is still connected: the case tests nothing";
        client << std::string_view("refused");
        client << std::string_view("refused too");
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 2000ms))
            << "the object never ended: each send its socket shut for sending refused was dropped, dropped " << client.dropped_writes();
        EXPECT_EQ(client.disconnected_events, 1u);
        EXPECT_EQ(client.system_error(), EPIPE);
        EXPECT_EQ(client.dropped_writes(), 0u) << "a send its socket shut for sending refused was dropped as one datagram's";
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram left a socket shut down for sending";
    }
    qb::io::async::listener::current.clear();
}
#endif

#if defined(__linux__)
// A datagram object whose socket the application shut for RECEIVING still sends what it queues.
// Linux reports such a socket readable and writable for good -- datagram_poll(): EPOLLIN|EPOLLRDHUP under RCV_SHUTDOWN,
// EPOLLOUT from its own buffer --, and a read that does not wait answers EAGAIN (measured on Linux 7.0: POLLIN|POLLOUT,
// recv EAGAIN): io<>'s dispatch returned at
// that read, before its write half, at every pass, on every backend, epoll included (3.3.0 the same) -- what was queued
// never left and the loop came back for ever. Red by reading until a read that would block served the writability its
// event carries; Linux-only: macOS hands such a socket a read of 0 (measured), which serves the write half already.
TEST(UdpDatagramOwnErrors, AnObjectWhoseSocketTheApplicationShutForReceivingStillSends) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        qb::io::socket generic;
        ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
        ASSERT_EQ(generic.connect(loopback_of(peer)), 0);

        Client client;
        client.transport() = qb::io::udp::socket(std::move(generic));
        client.start();
        ASSERT_EQ(::shutdown(client.transport().native_handle(), SHUT_RD), 0) << "errno " << errno;
        pump_for(20ms); // the loop has heard the socket shut for receiving
        client << std::string_view("x");
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 0; }, 1000ms))
            << "what the object queued never left its socket shut for receiving";
        EXPECT_EQ(datagram_within(peer, 1000ms), "x");
        EXPECT_EQ(client.dropped_writes(), 0u);
        EXPECT_EQ(client.disconnected_events, 0u);
    }
    qb::io::async::listener::current.clear();
}
#endif

// An error the loop reports with a readability and a writability ends the object, whose read finds nothing:
// libev's fd_kill() -- epoll_ctl refused the descriptor (ENOMEM, ENOSPC past max_user_watches) --
// stops the watcher and feeds it EV_ERROR|EV_READ|EV_WRITE. The read would block, and the dispatch returned there, then
// went on to the write half and returned: the object never told, its watcher stopped (red before at its end).
TEST(UdpDatagramOwnErrors, AnErrorTheLoopReportsWithAReadThatWouldBlockEndsTheObject) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Client client;
        ASSERT_TRUE(client.transport().init(AF_INET));
        client.setDestination(loopback_of(peer));
        client.start();
        client << std::string_view("queued");
        ASSERT_GT(client.pendingWrite(), 0u) << "the datagram left before the error was fed: the case tests nothing";
        client.killed_as_fd_kill_does();
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 1000ms))
            << "the object was never told of an error its loop reported with a read that would block";
        EXPECT_EQ(client.disconnected_events, 1u);
        EXPECT_EQ(client.system_error(), kKilledWatcherError) << "the object ended with its read's would-block";
    }
    qb::io::async::listener::current.clear();
}

// The same error ends the object whatever its read finds: the loop kills a VALID descriptor too --
// epoll_ctl's ENOMEM or ENOSPC, kqueue's errors, select and poll out of memory --, and there the read often delivers.
// Only a read that would block ended it: a datagram waiting was read and answered, the watcher left stopped, the
// object deaf for good and never told (red before: 0 ends). Nothing is queued; the peer's answer waits on the socket.
TEST(UdpDatagramOwnErrors, AnErrorTheLoopReportsWithAReadThatDeliversEndsTheObject) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Client client;
        ASSERT_TRUE(client.transport().init(AF_INET));
        client.setDestination(loopback_of(peer));
        client.start();
        client << std::string_view("before");
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 0; }));
        ASSERT_EQ(datagram_within(peer, 1000ms), "before");
        ASSERT_NE(peer.publish_to(peer.getSource(), "back", 4), nullptr);
        ASSERT_EQ(peer.write(), 4) << "error " << qb::io::socket::get_last_errno();
        ASSERT_GT(qb::io::socket::handle_read_ready(client.transport().native_handle(), qb::duration(std::chrono::seconds(1))), 0)
            << "the answer never reached the client"; // waited for without the loop: the dispatch reads it
        client.killed_as_fd_kill_does();
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 1000ms))
            << "the object was never told of an error its loop reported with a read that delivered";
        EXPECT_EQ(client.disconnected_events, 1u);
        EXPECT_EQ(client.system_error(), kKilledWatcherError);
        EXPECT_EQ(client.received, std::vector<std::string>{"back"}) << "what the dispatch read was not served first";
    }
    qb::io::async::listener::current.clear();
}

// The same for a read-only datagram object (`async::input`) (its own read that would block
// returned, the watcher left stopped -- red before: 0 ends). The kill is tested after the read:
// a datagram waiting is read and handed over before the object ends -- tested at the head, it was not.
TEST(UdpDatagramOwnErrors, AnErrorTheLoopReportsEndsAReadOnlyObject) {
    qb::io::async::init();
    {
        InputOnly reader;
        ASSERT_TRUE(reader.transport().init(AF_INET));
        ASSERT_EQ(reader.transport().bind(qb::io::endpoint().as_in("127.0.0.1", 0)), 0) << "errno " << errno;
        reader.start();
        qb::io::udp::socket sender;
        ASSERT_TRUE(sender.init(AF_INET));
        ASSERT_EQ(sender.write("x", 1, qb::io::endpoint().as_in("127.0.0.1", reader.transport().local_endpoint().port())), 1);
        ASSERT_GT(qb::io::socket::handle_read_ready(reader.transport().native_handle(), qb::duration(std::chrono::seconds(1))), 0)
            << "the datagram never reached the reader"; // waited for without the loop: the dispatch reads it
        reader.killed_as_fd_kill_does();
        EXPECT_TRUE(pump_until([&] { return reader.disconnected_events > 0; }, 1000ms))
            << "the read-only object was never told of an error its loop reported";
        EXPECT_EQ(reader.received, std::vector<std::string>{"x"}) << "the datagram waiting was not read before the end";
        EXPECT_EQ(reader.disconnected_events, 1u);
        EXPECT_EQ(reader.system_error(), kKilledWatcherError);
    }
    qb::io::async::listener::current.clear();
}

// The same error ends a write-only datagram object (`async::output`) after its write: it wrote one
// datagram and returned with the second queued, the watcher left stopped -- nothing started it again, every later
// publication queued behind it (red before: the peer read "a", 0 ends).
TEST(UdpDatagramOwnErrors, AnErrorTheLoopReportsEndsAWriteOnlyObject) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init(AF_INET));
        writer.setDestination(loopback_of(peer));
        writer.start();
        writer << std::string_view("a");
        writer << std::string_view("b");
        writer.killed_as_fd_kill_does();
        EXPECT_TRUE(pump_until([&] { return writer.disconnected_events > 0; }, 1000ms))
            << "the write-only object was never told of an error its loop reported, queued " << writer.pendingWrite();
        EXPECT_EQ(writer.disconnected_events, 1u);
        EXPECT_EQ(writer.system_error(), kKilledWatcherError);
    }
    qb::io::async::listener::current.clear();
}

// A write-only object whose loop killed its watcher in the dispatch whose write delivers its last datagram, and whose
// `on(event::eos)` then ends it itself (`disconnect()`): the socket the kill refused is closed, whoever ended the object,
// and the kill's error is told beside the handler's reason (it kept that socket, told its reason
// alone -- red with the lines that did so restored, a mutant).
TEST(UdpDatagramOwnErrors, AKillUnderAWriteOnlyObjectThatEndsItselfAtItsLastWriteClosesItsSocket) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        writer.end_at_eos = true;
        ASSERT_TRUE(writer.transport().init(AF_INET));
        writer.setDestination(loopback_of(peer));
        writer.start();
        writer << std::string_view("a");
        writer.killed_as_fd_kill_does();
        EXPECT_TRUE(pump_until([&] { return writer.disconnected_events > 0; }, 1000ms))
            << "the write-only object never ended, queued " << writer.pendingWrite();
        EXPECT_EQ(writer.eos_events, 1u) << "the write never delivered its datagram: the case tests nothing";
        EXPECT_EQ(writer.disconnected_events, 1u);
        EXPECT_EQ(writer.told_reason, 1) << "the handler's own reason was not the one told";
        EXPECT_EQ(writer.system_error(), kKilledWatcherError);
        EXPECT_EQ(writer.transport().native_handle(), qb::io::invalid_socket) << "the socket its loop killed the watcher of was kept";
    }
    qb::io::async::listener::current.clear();
}

// A write-only object told to `disconnect()` whose watcher the loop then kills -- the EV_UNDEF the disconnect() fed is
// cleared by the kill (fd_kill() stops the watcher first), and the dispatch meets the kill under the reason --: the
// socket its loop killed the watcher of is closed and the kill's error told beside the reason, as `async::io<>` and
// `async::input<>` do (it kept the socket, told the reason alone).
TEST(UdpDatagramOwnErrors, AWriteOnlyObjectToldToDisconnectThenKilledClosesItsSocket) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init(AF_INET));
        writer.setDestination(loopback_of(peer));
        writer.start();
        writer.disconnect();
        writer.killed_as_fd_kill_does();
        EXPECT_TRUE(pump_until([&] { return writer.disconnected_events > 0; }, 1000ms)) << "the write-only object never ended";
        EXPECT_EQ(writer.disconnected_events, 1u);
        EXPECT_EQ(writer.told_reason, 1) << "its own reason was not the one told";
        EXPECT_EQ(writer.system_error(), kKilledWatcherError) << "the kill under the reason was not read";
        EXPECT_EQ(writer.transport().native_handle(), qb::io::invalid_socket) << "the socket its loop killed the watcher of was kept";
    }
    qb::io::async::listener::current.clear();
}

// A write-only object whose watcher its loop kills with nothing queued is told no `event::eos` -- nothing was written --,
// then the kill's error; its twin, a datagram queued: written, ONE `eos`, then the kill's error (the kill's
// writability ran the write, which told `eos` for an empty queue).
TEST(UdpDatagramOwnErrors, AKilledWriteOnlyObjectIsToldEosOnlyForWhatWasQueued) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        for (const bool queued : {false, true}) {
            OutputOnly writer;
            ASSERT_TRUE(writer.transport().init(AF_INET));
            writer.setDestination(loopback_of(peer));
            writer.start();
            if (queued)
                writer << std::string_view("a");
            writer.killed_as_fd_kill_does();
            EXPECT_TRUE(pump_until([&] { return writer.disconnected_events > 0; }, 1000ms)) << "never ended, queued " << queued;
            EXPECT_EQ(writer.eos_events, queued ? 1u : 0u)
                << (queued ? "the datagram written was not told" : "an eos was told for nothing written");
            EXPECT_EQ(writer.system_error(), kKilledWatcherError);
            EXPECT_EQ(writer.transport().native_handle(), qb::io::invalid_socket);
            if (queued) {
                EXPECT_EQ(datagram_within(peer, 1000ms), "a") << "the datagram queued was not written";
            }
        }
    }
    qb::io::async::listener::current.clear();
}

// A write-only object, nothing queued, whose socket is closed behind it and whose watcher its loop then kills: no read or
// write of its own fails, so the kill's error is `set_killed_error()`'s answer for a descriptor GONE -- EBADF, WSAENOTSOCK
// on Windows (by reading) --, never ENOMEM, "a descriptor the backend could not watch" (that branch was
// held by no case; the read-only case meets EBADF through its read).
TEST(UdpDatagramOwnErrors, AKilledWriteOnlyObjectWhoseSocketWasClosedBehindItEndsWithTheGoneError) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init(AF_INET));
        writer.setDestination(loopback_of(peer));
        writer.start();
        ASSERT_EQ(QB_CLOSESOCKET(writer.transport().native_handle()), 0) << "error " << qb::io::socket::get_last_errno();
        writer.killed_as_fd_kill_does(); // what select's and poll's fd_ebadf() do then
        EXPECT_TRUE(pump_until([&] { return writer.disconnected_events > 0; }, 1000ms)) << "the write-only object never ended";
        EXPECT_EQ(writer.disconnected_events, 1u);
        EXPECT_EQ(writer.eos_events, 0u);
#ifdef _WIN32
        EXPECT_EQ(writer.system_error(), WSAENOTSOCK);
#else
        EXPECT_EQ(writer.system_error(), EBADF) << "a descriptor gone was told as one the backend could not watch";
#endif
    }
    qb::io::async::listener::current.clear();
}

// A descriptor closed behind a read-only object reports its own error, EBADF, as 3.3.0 did -- the kill is tested after
// the read, whose error wins (tested before it, the object ended with ENOMEM, "out of memory").
TEST(UdpDatagramOwnErrors, ADescriptorClosedBehindAReadOnlyObjectReportsEbadf) {
    qb::io::async::init();
    {
        InputOnly reader;
        ASSERT_TRUE(reader.transport().init(AF_INET));
        ASSERT_EQ(reader.transport().bind(qb::io::endpoint().as_in("127.0.0.1", 0)), 0) << "errno " << errno;
        reader.start();
        // Closed behind the object, through the system's socket close: on Windows `::close()` is the C runtime's, which
        // a SOCKET is no descriptor of -- its invalid-parameter handler ended the process (0xc0000409).
        ASSERT_EQ(QB_CLOSESOCKET(reader.transport().native_handle()), 0) << "error " << qb::io::socket::get_last_errno();
        reader.killed_as_fd_kill_does(); // what select's and poll's fd_ebadf() do then
        EXPECT_TRUE(pump_until([&] { return reader.disconnected_events > 0; }, 1000ms));
        EXPECT_EQ(reader.disconnected_events, 1u);
#ifdef _WIN32
        EXPECT_EQ(reader.system_error(), WSAENOTSOCK);
#else
        EXPECT_EQ(reader.system_error(), EBADF);
#endif
    }
    qb::io::async::listener::current.clear();
}

// A kill the loop reports in the dispatch whose write delivers the last of a `close_after_deliver()` drain:
// delivered, nothing to linger for -- a datagram object --, the dispatch went to its end straight from
// the write, past the test of the kill that sets the error, and reported a thread's last error no call of it had set
// (red before this fix: the EDOM the case leaves there, or 0). It ends with the error a kill sets.
TEST(UdpDatagramOwnErrors, AKillUnderTheLastWriteOfADrainEndsWithTheKillsErrorNeverAStaleOne) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Client client;
        ASSERT_TRUE(client.transport().init(AF_INET));
        client.setDestination(loopback_of(peer));
        client.start();
        client << std::string_view("last");
        client.close_after_deliver();
        client.killed_as_fd_kill_does();
        qb::io::socket::set_last_errno(EDOM); // a value no call of the dispatch sets: what a stale error reads
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 1000ms));
        EXPECT_EQ(client.disconnected_events, 1u);
        EXPECT_NE(client.system_error(), EDOM) << "the end reported a last error no call of its dispatch set";
        EXPECT_EQ(client.system_error(), kKilledWatcherError);
        EXPECT_EQ(datagram_within(peer, 1000ms), "last") << "the drain was not delivered";
    }
    qb::io::async::listener::current.clear();
}

#ifndef _WIN32
/// A read-only object over a descriptor that is valid and is no socket: a pipe, under a file transport.
class PipeReader
    : public qb::io::async::input<PipeReader>
    , public qb::io::transport::file {
public:
    using Protocol = qb::protocol::text::command<PipeReader>;

    std::vector<std::string> received;
    std::size_t              disconnected_events = 0;

    PipeReader() {
        this->template switch_protocol<Protocol>(*this);
    }
    ~PipeReader() {
        this->_async_event.stop();
    }
    /// What libev's fd_kill() does to the watcher of a descriptor its backend refused (kqueue refuses /dev/null).
    void
    killed_as_fd_kill_does() noexcept {
        qb::io::test::plant_the_loops_kill(this->_async_event);
    }
    void
    on(Protocol::message &&msg) {
        received.emplace_back(msg.text);
    }
    void
    on(qb::io::async::event::disconnected &&) {
        ++disconnected_events;
    }
};

// A killed watcher of a VALID descriptor that is no socket -- a pipe -- ends its object with the error of a descriptor
// the backend could not watch, ENOMEM: the system answers the question of its type ENOTSOCK,
// which was taken for "gone" and reported (red before this fix: ENOTSOCK). EBADF alone is a descriptor gone.
TEST(UdpDatagramOwnErrors, AKilledWatcherOfAValidPipeEndsWithEnomemNeverEnotsock) {
    int fds[2] = {-1, -1};
    ASSERT_EQ(::pipe(fds), 0) << "errno " << errno;
    ASSERT_EQ(::fcntl(fds[0], F_SETFL, ::fcntl(fds[0], F_GETFL) | O_NONBLOCK), 0) << "errno " << errno;
    qb::io::async::init();
    {
        PipeReader reader;
        ASSERT_EQ(reader.transport().open(fds[0]), fds[0]) << "errno " << errno;
        reader.start();
        ASSERT_EQ(::write(fds[1], "x\n", 2), 2) << "errno " << errno;
        reader.killed_as_fd_kill_does();
        EXPECT_TRUE(pump_until([&] { return reader.disconnected_events > 0; }, 1000ms));
        EXPECT_EQ(reader.disconnected_events, 1u);
        EXPECT_EQ(reader.received, std::vector<std::string>{"x"}) << "what the pipe held was not read before the end";
        EXPECT_EQ(reader.system_error(), ENOMEM) << "a valid descriptor that is no socket was reported as gone";
    }
    ::close(fds[1]);
    qb::io::async::listener::current.clear();
}
#endif

/// A client whose handler kills its own watcher, as fd_kill() does, then runs the loop: a nested run under its read
/// pass, which dispatches the error to the client and sees it refused.
class KilledUnderItsReadPass : public qb::io::async::udp::client<KilledUnderItsReadPass> {
public:
    using Protocol = WholeDatagram<KilledUnderItsReadPass>;

    std::size_t received            = 0;
    std::size_t disconnected_events = 0;
    bool        refused_under_pass  = false; ///< the nested run dispatched the error under the read pass

    void
    on(Protocol::message &&) {
        ++received;
        qb::io::test::plant_the_loops_kill(this->_async_event);
        for (int i = 0; i < 4 && this->_async_event.is_pending(); ++i)
            (void) qb::io::async::run(EVRUN_NOWAIT); // the error is dispatched here, and refused
        refused_under_pass = !this->_async_event.is_pending();
    }
    void
    on(qb::io::async::event::disconnected &&) {
        ++disconnected_events;
    }
};

// A kill the object refused under its read pass is not lost -- and nothing keeps it: the event
// a dispatch is handed is its watcher's own, which the nested dispatch rewrote, and io<>'s test after its write half
// meets the error there (measured: green before any keep of the refused kill, and with one, since dropped). The case
// pins that mechanism: it goes red if a dispatch ever tests a copy of its event, or the refusal stops rewriting it.
TEST(UdpDatagramOwnErrors, AnErrorTheLoopReportsUnderTheObjectsReadPassEndsIt) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        KilledUnderItsReadPass client;
        ASSERT_TRUE(client.transport().init(AF_INET));
        client.setDestination(loopback_of(peer));
        client.start();
        client << std::string_view("ask");
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 0; }));
        ASSERT_EQ(datagram_within(peer, 1000ms), "ask");
        ASSERT_NE(peer.publish_to(peer.getSource(), "ans", 3), nullptr);
        ASSERT_EQ(peer.write(), 3) << "error " << qb::io::socket::get_last_errno();
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 1000ms))
            << "the object never ended: a kill refused under its read pass was lost, read " << client.received;
        EXPECT_TRUE(client.refused_under_pass) << "the nested run never dispatched the error: the case tests nothing";
        EXPECT_EQ(client.received, 1u);
        EXPECT_EQ(client.disconnected_events, 1u);
        EXPECT_EQ(client.system_error(), kKilledWatcherError);
    }
    qb::io::async::listener::current.clear();
}

/// A read-only datagram object (`async::input`) whose handler does what `KilledUnderItsReadPass`'s does.
class ReaderKilledUnderItsReadPass
    : public qb::io::async::input<ReaderKilledUnderItsReadPass>
    , public qb::io::transport::udp {
public:
    using Protocol = WholeDatagram<ReaderKilledUnderItsReadPass>;

    std::size_t received            = 0;
    std::size_t disconnected_events = 0;
    bool        refused_under_pass  = false;
    bool        and_disconnect      = false; ///< the handler also ends the object itself, in that dispatch
    int         told_reason         = -99;

    ReaderKilledUnderItsReadPass() {
        this->template switch_protocol<Protocol>(*this);
    }
    ~ReaderKilledUnderItsReadPass() {
        this->_async_event.stop(); // before transport::udp, a later base, closes the socket
    }
    void
    on(Protocol::message &&) {
        ++received;
        qb::io::test::plant_the_loops_kill(this->_async_event);
        for (int i = 0; i < 4 && this->_async_event.is_pending(); ++i)
            (void) qb::io::async::run(EVRUN_NOWAIT);
        refused_under_pass = !this->_async_event.is_pending();
        if (and_disconnect)
            this->disconnect();
    }
    void
    on(qb::io::async::event::disconnected &&e) {
        ++disconnected_events;
        told_reason = e.reason;
    }
};

// The same for a read-only object, whose test of the kill now stands after its read: at its dispatch's head, before
// the read, the kill refused under the read pass was lost -- the watcher stopped, the object deaf for good (red
// before this fix: 0 ends). It pins the same mechanism.
TEST(UdpDatagramOwnErrors, AnErrorTheLoopReportsUnderAReadOnlyObjectsReadPassEndsIt) {
    qb::io::async::init();
    {
        ReaderKilledUnderItsReadPass reader;
        ASSERT_TRUE(reader.transport().init(AF_INET));
        ASSERT_EQ(reader.transport().bind(qb::io::endpoint().as_in("127.0.0.1", 0)), 0) << "errno " << errno;
        reader.start();
        qb::io::udp::socket sender;
        ASSERT_TRUE(sender.init(AF_INET));
        auto const to = qb::io::endpoint().as_in("127.0.0.1", reader.transport().local_endpoint().port());
        ASSERT_EQ(sender.write("x", 1, to), 1) << "errno " << errno;
        EXPECT_TRUE(pump_until([&] { return reader.disconnected_events > 0; }, 1000ms))
            << "the read-only object never ended: a kill refused under its read pass was lost, read " << reader.received;
        EXPECT_TRUE(reader.refused_under_pass) << "the nested run never dispatched the error: the case tests nothing";
        EXPECT_EQ(reader.received, 1u);
        EXPECT_EQ(reader.disconnected_events, 1u);
        EXPECT_EQ(reader.system_error(), kKilledWatcherError);
    }
    qb::io::async::listener::current.clear();
}

// A read-only object whose loop killed its watcher in the dispatch whose handler also ends it (`disconnect()`): the
// socket the kill refused is closed, whoever ended the object, and the kill's error is told beside the handler's
// reason (an object that ended itself kept the socket its backend could not watch, for a
// restart). The read pass's rewritten event carries the kill to the test after the read, as in the case above.
TEST(UdpDatagramOwnErrors, AKillUnderAReadOnlyObjectWhoseHandlerEndsItClosesItsSocket) {
    qb::io::async::init();
    {
        ReaderKilledUnderItsReadPass reader;
        reader.and_disconnect = true;
        ASSERT_TRUE(reader.transport().init(AF_INET));
        ASSERT_EQ(reader.transport().bind(qb::io::endpoint().as_in("127.0.0.1", 0)), 0) << "errno " << errno;
        reader.start();
        qb::io::udp::socket sender;
        ASSERT_TRUE(sender.init(AF_INET));
        auto const to = qb::io::endpoint().as_in("127.0.0.1", reader.transport().local_endpoint().port());
        ASSERT_EQ(sender.write("x", 1, to), 1) << "errno " << errno;
        EXPECT_TRUE(pump_until([&] { return reader.disconnected_events > 0; }, 1000ms)) << "the read-only object never ended";
        EXPECT_TRUE(reader.refused_under_pass) << "the nested run never dispatched the error: the case tests nothing";
        EXPECT_EQ(reader.disconnected_events, 1u);
        EXPECT_EQ(reader.told_reason, 1) << "the handler's own reason was not the one told";
        EXPECT_EQ(reader.system_error(), kKilledWatcherError);
        EXPECT_EQ(reader.transport().native_handle(), qb::io::invalid_socket) << "the socket its loop killed the watcher of was kept";
    }
    qb::io::async::listener::current.clear();
}

// qb's own EV_UNDEF carries every bit, EV_ERROR's too: it is never a watcher its loop killed.
// A `disconnect()` whose EV_UNDEF stays pending across a `start()` -- the object stopped, told to disconnect, started
// again before its loop ran -- breaks the start() contract, which a build without NDEBUG stops there (Huly QB-202). A
// release build goes on, as 3.3 did: the restarted object, its reason zeroed, takes the event as a readability with
// nothing to read and a writability, and writes. EV_UNDEF read as a kill ended it there, `system_error()` the
// read's would-block (red that way: 1 end, EAGAIN).
TEST(UdpDatagramOwnErrorsDeathTest, AnObjectStartedAgainUnderAPendingDisconnectGoesOnInARelease) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Client client;
        ASSERT_TRUE(client.transport().init(AF_INET));
        client.setDestination(loopback_of(peer));
        client.start();
        client.stop();
        client.disconnect(); // fed to a stopped watcher: pending until the loop runs
#ifdef NDEBUG
        client.start();
        client << std::string_view("x");
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 0; }));
        pump_for(50ms);
        EXPECT_EQ(client.disconnected_events, 0u) << "the restarted object ended on its own EV_UNDEF, error " << client.system_error();
        EXPECT_EQ(datagram_within(peer, 1000ms), "x");
#else
        EXPECT_DEATH(client.start(), "while a disconnect\\(\\) is pending");
#endif
    }
    qb::io::async::listener::current.clear();
}

// The same restart with NOTHING queued: qb's own EV_UNDEF is no kill, so its write half runs and tells `eos` for the
// empty queue, as 3.3.0 did -- kept: the CHANGELOG's "a write call with an empty queue outside a kill tells `eos`".
// Under the loop's kill the same empty queue tells none (`AnIdleStreamObjectTheLoopKillsIsToldNoEos`).
TEST(UdpDatagramOwnErrorsDeathTest, AnObjectStartedAgainUnderAPendingDisconnectWithNothingQueuedIsToldEosInARelease) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        Client client;
        ASSERT_TRUE(client.transport().init(AF_INET));
        client.setDestination(loopback_of(peer));
        client.start();
        client.stop();
        client.disconnect(); // fed to a stopped watcher: pending until the loop runs
#ifdef NDEBUG
        client.start();
        pump_for(50ms);
        EXPECT_EQ(client.disconnected_events, 0u) << "the restarted object ended on its own EV_UNDEF";
        EXPECT_EQ(client.eos_events, 1u) << "qb's own EV_UNDEF with nothing queued told no eos: it is no kill";
        EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>");
#else
        EXPECT_DEATH(client.start(), "while a disconnect\\(\\) is pending");
#endif
    }
    qb::io::async::listener::current.clear();
}

#if !defined(_WIN32) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// An AF_UNIX server answers a peer that shut its receiving side -- connected to the server, as XNU takes that shutdown
// of a connected socket alone -- and goes on serving the other peers. Linux refuses the answer
// with EPIPE (`unix_dgram_sendmsg()`, read, not run): the server ended there, every other peer unserved, while EPIPE was
// no datagram's own error. macOS refuses it with EINVAL (measured), which was one already: a pin on macOS.
TEST(UdpDatagramOwnErrors, AnAfUnixServerGoesOnWhenOnePeerShutItsReceivingSide) {
    const unix_path server_path{"shut-server"};
    const unix_path a_path{"shut-a"};
    const unix_path b_path{"shut-b"};
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0) << "errno " << errno;
        server.start();
        qb::io::socket a;
        ASSERT_TRUE(a.open(AF_UNIX, SOCK_DGRAM, 0));
        ASSERT_EQ(a.bind(a_path.endpoint()), 0) << "errno " << errno;
        ASSERT_EQ(a.connect(server_path.endpoint()), 0) << "errno " << errno;
        qb::io::udp::socket b;
        ASSERT_EQ(b.bind_un(b_path.path), 0) << "errno " << errno;

        ASSERT_EQ(qb::io::socket::send(a.native_handle(), "reply", 5), 5) << "errno " << errno;
        ASSERT_EQ(::shutdown(a.native_handle(), SHUT_RD), 0) << "errno " << errno;
        EXPECT_TRUE(pump_until([&] { return server.dropped_writes() > 0u || server.disconnected_events > 0; }, 2000ms))
            << "the server never answered the peer that shut its receiving side";
        EXPECT_EQ(server.disconnected_events, 0u) << "one peer's refusal ended the server, error " << server.system_error();
        EXPECT_EQ(server.dropped_writes(), 1u) << "the answer the peer refused is not dropped and counted";

        ASSERT_EQ(b.write("reply", 5, server_path.endpoint()), 5) << "errno " << errno;
        std::vector<std::string> b_read;
        EXPECT_TRUE(pump_until([&] {
            char             buffer[64];
            qb::io::endpoint from;
            while (qb::io::socket::handle_read_ready(b.native_handle(), qb::duration::zero()) > 0) {
                const int n = b.read(buffer, sizeof(buffer), from);
                if (n < 0)
                    break;
                b_read.emplace_back(buffer, static_cast<std::size_t>(n));
            }
            return !b_read.empty() || server.disconnected_events > 0;
        })) << "the other peer was not answered";
        EXPECT_EQ(b_read, std::vector<std::string>{"pong"}) << "the server no longer serves its other peers";
        EXPECT_EQ(server.disconnected_events, 0u);
    }
}
#endif

#if !defined(_WIN32) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// A socket pair whose other end shut its receiving side refuses every send for good: Linux
// answers EPIPE (measured, Linux 7.0), macOS EINVAL (measured -- and nothing else measured gives a send that
// reaches the peer EINVAL there: a size answers EMSGSIZE, a full peer ENOBUFS, the socket's own shutdown EPIPE, a peer
// gone ECONNRESET then EDESTADDRREQ). The object ends, as on Linux (red on macOS before: each such send dropped).
// macOS also stops reporting the socket writable (measured: poll, select and kqueue alike): a datagram with no
// destination waits for a writability (`head_writes_on()`) that never comes, never written -- 3.3 the same, a limit
// pinned here -- until a dispatch's write half writes it: the pair's next datagram, read.
TEST(UdpDatagramOwnErrors, AnObjectWhosePairShutItsReceivingSideEnds) {
    int pair[2] = {-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_DGRAM, 0, pair), 0) << "errno " << errno;
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        qb::io::socket mine;
        mine = pair[0];
        Client client;
        client.transport() = qb::io::udp::socket(std::move(mine));
        client.start();
        ASSERT_EQ(::shutdown(pair[1], SHUT_RD), 0) << "errno " << errno;
        client << std::string_view("refused"); // no destination: the pair
        client << std::string_view("refused too");
#if defined(__APPLE__)
        pump_for(200ms);
        EXPECT_EQ(client.writes, 0u) << "macOS reported the socket writable: the documented limit no longer holds";
        EXPECT_EQ(client.disconnected_events, 0u);
        ASSERT_EQ(::send(pair[1], "wake", 4, 0), 4) << "errno " << errno;
#endif
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 2000ms))
            << "the object never ended: each send its pair refused for good was dropped, dropped " << client.dropped_writes() << ", writes "
            << client.writes << ", queued " << client.pendingWrite();
        EXPECT_EQ(client.disconnected_events, 1u);
#if defined(__APPLE__)
        EXPECT_EQ(client.system_error(), EINVAL);
#else
        EXPECT_EQ(client.system_error(), EPIPE);
#endif
        EXPECT_EQ(client.dropped_writes(), 0u);
    }
    ::close(pair[1]);
}

// The same pair shuts its receiving side AFTER a pass of the object that ended on its budget, datagrams left: what
// the pass left is written by the object's own next pass, which no writability has to announce (macOS reports none
// for such a socket), and the refusal ends the object -- with no datagram from the pair to wake it. (While a budget
// pass left writability alone watched, the object waited there for good on macOS, its reads suspended too.)
TEST(UdpDatagramOwnErrors, AnObjectWhosePairShutItsReceivingSideAfterABudgetPassEnds) {
    constexpr std::size_t budget  = static_cast<std::size_t>(qb::io::async::detail::datagrams_a_pass);
    int                   pair[2] = {-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_DGRAM, 0, pair), 0) << "errno " << errno;
    // macOS charges a pair's datagrams to the receiving end's buffer, 4 KiB by default: room for more than a pass writes.
    const int room = 1 << 18;
    ASSERT_EQ(::setsockopt(pair[1], SOL_SOCKET, SO_RCVBUF, &room, sizeof(room)), 0) << "errno " << errno;
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        qb::io::socket mine;
        mine = pair[0];
        Client client;
        client.transport() = qb::io::udp::socket(std::move(mine));
        ASSERT_EQ(client.transport().set_nonblocking(true), 0);
        client.start();
        for (std::size_t i = 0; i < budget + 16; ++i) {
            ASSERT_TRUE(client.qb::io::transport::udp::publish("x", 1));
        }
        client.ready_to_write();
        qb::io::async::run(EVRUN_NOWAIT);
        ASSERT_EQ(client.writes, budget) << "the first pass did not end on its budget: the case proves nothing";
        ASSERT_NE(client.pendingWrite(), 0u);
        ASSERT_EQ(client.dropped_writes(), 0u) << "the pair refused a datagram of the first pass: the case proves nothing";
        ASSERT_EQ(::shutdown(pair[1], SHUT_RD), 0) << "errno " << errno;
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 2000ms))
            << "the object never ended: writes " << client.writes << ", queued " << client.pendingWrite() << ", readability "
            << (client.is_reading() ? "watched" : "not watched") << ", writability " << (client.is_writing() ? "watched" : "not watched");
        EXPECT_EQ(client.disconnected_events, 1u);
#if defined(__APPLE__)
        EXPECT_EQ(client.system_error(), EINVAL);
#else
        EXPECT_EQ(client.system_error(), EPIPE);
#endif
    }
    ::close(pair[1]);
}

// The same for an answer to what the object read from its pair: named to the pair's nameless
// address, which macOS refuses on a connected socket (EISCONN) and `udp::socket::write()` then sends unnamed -- the pair
// refusing it with EINVAL --, while Linux reports an unbound sender with no address at all: an answer with no
// destination, refused with EPIPE. Either way the datagram reached the peer: the object ends (red on macOS before).
TEST(UdpDatagramOwnErrors, AnObjectWhosePairShutItsReceivingSideEndsAtItsAnswer) {
    int pair[2] = {-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_DGRAM, 0, pair), 0) << "errno " << errno;
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        qb::io::socket mine;
        mine = pair[0];
        Client client;
        client.transport() = qb::io::udp::socket(std::move(mine));
        client.start();
        ASSERT_EQ(::send(pair[1], "ask", 3, 0), 3) << "errno " << errno;
        ASSERT_TRUE(pump_until([&] { return !client.received.empty() || client.disconnected_events > 0; }, 1000ms));
        ASSERT_EQ(client.received, std::vector<std::string>{"ask"});
        ASSERT_EQ(::shutdown(pair[1], SHUT_RD), 0) << "errno " << errno;
        client << std::string_view("answer"); // to the source of what it read: the pair
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 2000ms))
            << "the object never ended: its answer, refused for good, was dropped, dropped " << client.dropped_writes();
        EXPECT_EQ(client.disconnected_events, 1u);
        EXPECT_EQ(client.dropped_writes(), 0u);
    }
    ::close(pair[1]);
}

// A client connected to an AF_UNIX server that exited ends at its next send.
// Linux answers a send through the association ECONNREFUSED -- disconnecting the socket there -- and every later
// one ENOTCONN, for ever, the server's path bound again or not (measured, Linux 7.0): each was dropped and counted, the
// client never told, where 3.3.0 ended at the ECONNREFUSED. The client was adopted connected to its AF_UNIX server,
// which its socket knows: there ECONNREFUSED is that peer gone, never a transient report, and the object ends at once
// (a rule that dropped it left the end to the ENOTCONN that followed: a client that sent once waited for ever).
// macOS answers ECONNRESET first, then EDESTADDRREQ (measured): it ended there, and does.
TEST(UdpDatagramOwnErrors, AClientConnectedToAnAfUnixServerThatExitedEnds) {
    const unix_path server_path{"gone-server"};
    const unix_path own_path{"gone-client"};
    auto            server = std::make_unique<qb::io::transport::udp>();
    ASSERT_TRUE(server->transport().init(AF_UNIX));
    ASSERT_EQ(server->transport().bind(server_path.endpoint()), 0) << "errno " << errno;
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.bind(own_path.endpoint()), 0) << "errno " << errno;
    ASSERT_EQ(generic.connect(server_path.endpoint()), 0) << "errno " << errno;
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        Client client;
        client.transport() = qb::io::udp::socket(std::move(generic));
        client.start();
        client << std::string_view("before"); // no destination: the server it is connected to
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 0; }));
        ASSERT_EQ(datagram_within(*server, 1000ms), "before");
        server.reset(); // the server exits
        client << std::string_view("after");
        client << std::string_view("after too");
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 2000ms))
            << "the client never ended: each send to its server, gone, was dropped, dropped " << client.dropped_writes();
        EXPECT_EQ(client.disconnected_events, 1u);
#if defined(__linux__)
        EXPECT_EQ(client.system_error(), ECONNREFUSED);
#else
        EXPECT_EQ(client.system_error(), ECONNRESET);
#endif
        EXPECT_EQ(client.dropped_writes(), 0u) << "a send to the server gone was dropped: the client was told late, or never";
    }
}
#endif

#if defined(__linux__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// A socket pair's other end that took a name AFTER the object adopted its socket -- bound to a path here -- is still its
// peer: the object answers what it read from that end by that name, and once the end is gone the lookup of the name
// answers ECONNREFUSED, which disconnects nothing: each answer was dropped for ever, the object never told.
// The object's socket was adopted connected to a peer with no name (`udp::socket` keeps it, unnamed),
// and its first answer named to an AF_UNIX destination learns the peer's name from the peer itself (getpeername()):
// that answer, and every later one, goes through the association, and the object ends at the first after the end is
// gone. A case that binds the name BEFORE the adoption -- a named peer, sent
// to through the association -- reaches none of this: the rule's two mutants were caught by it on no CI row.
TEST(UdpDatagramOwnErrors, AnObjectWhoseSocketPairPeerTookANameEndsWhenThatPeerIsGone) {
    const unix_path other_path{"pair-named"};
    int             pair[2] = {-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_DGRAM, 0, pair), 0) << "errno " << errno;
    qb::io::socket generic(pair[0]);
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        Client client;
        client.transport() = qb::io::udp::socket(std::move(generic)); // adopted: its peer has no name yet
        const auto name    = other_path.endpoint();
        ASSERT_EQ(::bind(pair[1], &name.sa_, name.len()), 0) << "errno " << errno; // the name, taken after the adoption
        client.start();
        ASSERT_EQ(::send(pair[1], "ask", 3, 0), 3) << "errno " << errno;
        ASSERT_TRUE(pump_until([&] { return !client.received.empty() || client.disconnected_events > 0; }));
        ASSERT_EQ(client.getSource().af(), AF_UNIX);
        ASSERT_GT(client.getSource().len(), offsetof(sockaddr_un, sun_path)) << "the other end's name was not read";
        client << std::string_view("ans"); // named: to the source of what it read
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 0; }));
        char answer[8] = {};
        ASSERT_EQ(::recv(pair[1], answer, sizeof(answer), MSG_DONTWAIT), 3) << "the answer did not reach the other end";
        ASSERT_EQ(::close(pair[1]), 0) << "errno " << errno; // the other end is gone, its path left
        client << std::string_view("again");
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }))
            << "the object was never told its peer is gone, dropped " << client.dropped_writes();
        EXPECT_EQ(client.disconnected_events, 1u);
        EXPECT_EQ(client.system_error(), ECONNREFUSED);
        EXPECT_EQ(client.dropped_writes(), 0u);
    }
}

// A socket pair's other end that took a name after the adoption, ALIVE, whose path was unlinked: the object's answer
// to what it read from that end is named, and reaches it all the same -- through the association, the name learned
// as the peer's (getpeername()) -- as a peer named at the adoption is reached (the name's
// failed lookup, ENOENT, was taken for the peer's end, and the object ended, the live peer reading nothing).
TEST(UdpDatagramOwnErrors, AnObjectWhoseLaterNamedPairPeerIsAliveAndLostItsPathStillReachesIt) {
    const unix_path other_path{"pair-unlinked"};
    int             pair[2] = {-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_DGRAM, 0, pair), 0) << "errno " << errno;
    qb::io::socket generic(pair[0]);
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        Client client;
        client.transport() = qb::io::udp::socket(std::move(generic)); // adopted: its peer has no name yet
        const auto name    = other_path.endpoint();
        ASSERT_EQ(::bind(pair[1], &name.sa_, name.len()), 0) << "errno " << errno;
        client.start();
        ASSERT_EQ(::send(pair[1], "ask", 3, 0), 3) << "errno " << errno;
        ASSERT_TRUE(pump_until([&] { return !client.received.empty() || client.disconnected_events > 0; }));
        ASSERT_GT(client.getSource().len(), offsetof(sockaddr_un, sun_path)) << "the other end's name was not read";
        ASSERT_EQ(::unlink(other_path.path.c_str()), 0) << "errno " << errno; // the other end stays ALIVE
        client << std::string_view("ans");                                    // named: to a path no longer there
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 0; }));
        char answer[8] = {};
        EXPECT_EQ(::recv(pair[1], answer, sizeof(answer), MSG_DONTWAIT), 3) << "the answer never reached the live peer";
        EXPECT_EQ(client.disconnected_events, 0u) << "the object ended though its peer is alive, error " << client.system_error();
        EXPECT_EQ(client.dropped_writes(), 0u);
    }
    ::close(pair[1]);
}

// The same peer GONE, its path unlinked too: the name's lookup answers ENOENT, which is no peer's end; through the
// association the dead peer answers ECONNREFUSED, and the object ends there, told (no case
// held that arm).
TEST(UdpDatagramOwnErrors, AnObjectWhoseLaterNamedPairPeerIsGoneWithItsPathEnds) {
    const unix_path other_path{"pair-gone-unlinked"};
    int             pair[2] = {-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_DGRAM, 0, pair), 0) << "errno " << errno;
    qb::io::socket generic(pair[0]);
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        Client client;
        client.transport() = qb::io::udp::socket(std::move(generic)); // adopted: its peer has no name yet
        const auto name    = other_path.endpoint();
        ASSERT_EQ(::bind(pair[1], &name.sa_, name.len()), 0) << "errno " << errno;
        client.start();
        ASSERT_EQ(::send(pair[1], "ask", 3, 0), 3) << "errno " << errno;
        ASSERT_TRUE(pump_until([&] { return !client.received.empty() || client.disconnected_events > 0; }));
        ASSERT_EQ(::close(pair[1]), 0) << "errno " << errno;                  // the other end is gone
        ASSERT_EQ(::unlink(other_path.path.c_str()), 0) << "errno " << errno; // and its path
        client << std::string_view("ans");                                    // named: ENOENT by its name
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }))
            << "the object was never told its peer is gone, dropped " << client.dropped_writes();
        EXPECT_EQ(client.disconnected_events, 1u);
        EXPECT_EQ(client.system_error(), ECONNREFUSED);
        EXPECT_EQ(client.dropped_writes(), 0u);
    }
}

// The same peer gone, and ANOTHER socket bound at its path before the object answers: the object's datagram goes to its
// peer through the association -- the name, learned as the peer's at that first named send, compared in memory from
// there --, where the dead peer answers ECONNREFUSED and the object ends; the new socket receives nothing (it
// went by name to the new socket, whose answers the kernel refused, EPERM, the object told nothing).
TEST(UdpDatagramOwnErrors, AnObjectWhoseLaterNamedPairPeerIsGoneAndItsNameTakenEndsNeverReachingTheNewSocket) {
    const unix_path other_path{"pair-taken"};
    int             pair[2] = {-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_DGRAM, 0, pair), 0) << "errno " << errno;
    qb::io::socket generic(pair[0]);
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        Client client;
        client.transport() = qb::io::udp::socket(std::move(generic)); // adopted: its peer has no name yet
        const auto name    = other_path.endpoint();
        ASSERT_EQ(::bind(pair[1], &name.sa_, name.len()), 0) << "errno " << errno;
        client.start();
        ASSERT_EQ(::send(pair[1], "ask", 3, 0), 3) << "errno " << errno;
        ASSERT_TRUE(pump_until([&] { return !client.received.empty() || client.disconnected_events > 0; }));
        ASSERT_EQ(::close(pair[1]), 0) << "errno " << errno; // the other end is gone
        std::error_code ec;
        std::filesystem::remove(other_path.path, ec);
        qb::io::transport::udp taken;
        ASSERT_TRUE(taken.transport().init(AF_UNIX));
        ASSERT_EQ(taken.transport().bind(other_path.endpoint()), 0) << "errno " << errno; // another socket at the name
        client << std::string_view("ans");                                                // named: the name another socket holds now
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }))
            << "the object was never told its peer is gone, dropped " << client.dropped_writes();
        EXPECT_EQ(client.disconnected_events, 1u);
        EXPECT_EQ(client.system_error(), ECONNREFUSED);
        EXPECT_EQ(datagram_within(taken, 200ms), "<nothing>") << "the datagram went by name, to the socket that took the name";
    }
}

// The same peer named by Linux itself: a socket pair's other end that passes credentials (SO_PASSCRED) is bound to an
// abstract name at its first send -- an autobind --, which the object reads as the source and answers by. Once that
// end is gone, the name has no socket: ECONNREFUSED, disconnecting nothing -- each answer dropped for ever, the object
// never told. It ends at its first answer.
TEST(UdpDatagramOwnErrors, AnObjectWhoseSocketPairPeerWasAutoboundEndsWhenThatPeerIsGone) {
    int pair[2] = {-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_DGRAM, 0, pair), 0) << "errno " << errno;
    const int passes = 1;
    ASSERT_EQ(::setsockopt(pair[1], SOL_SOCKET, SO_PASSCRED, &passes, sizeof(passes)), 0) << "errno " << errno;
    qb::io::socket generic(pair[0]);
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        Client client;
        client.transport() = qb::io::udp::socket(std::move(generic)); // adopted: its peer has no name
        client.start();
        ASSERT_EQ(::send(pair[1], "ask", 3, 0), 3) << "errno " << errno; // autobinds the other end
        ASSERT_TRUE(pump_until([&] { return !client.received.empty() || client.disconnected_events > 0; }));
        ASSERT_EQ(client.getSource().af(), AF_UNIX);
        ASSERT_GT(client.getSource().len(), offsetof(sockaddr_un, sun_path) + 1u) << "the other end was not autobound";
        ASSERT_EQ(client.getSource().un_.sun_path[0], '\0') << "the autobound name is not an abstract one";
        client << std::string_view("ans"); // named: to the abstract name it read
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 0; }));
        char answer[8] = {};
        ASSERT_EQ(::recv(pair[1], answer, sizeof(answer), MSG_DONTWAIT), 3) << "the answer did not reach the other end";
        ASSERT_EQ(::close(pair[1]), 0) << "errno " << errno; // the other end is gone, and its abstract name with it
        client << std::string_view("again");
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }))
            << "the object was never told its peer is gone, dropped " << client.dropped_writes();
        EXPECT_EQ(client.disconnected_events, 1u);
        EXPECT_EQ(client.system_error(), ECONNREFUSED);
        EXPECT_EQ(client.dropped_writes(), 0u);
    }
}
#endif

#if !defined(_WIN32) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// An object on one end of a socket pair ends at its first send once the other end is gone:
// Linux reports that end with no name -- unbound --, so the peer the socket was adopted connected to has none, and a
// send through the association answers ECONNREFUSED as for a named peer. The object ended only at the ENOTCONN of a
// second send -- a one-shot sender never told --, where 3.3.0 ended at the first. macOS answers ECONNRESET (measured).
TEST(UdpDatagramOwnErrors, AnObjectOnOneEndOfASocketPairEndsAtItsFirstSendOnceTheOtherEndIsGone) {
    int pair[2] = {-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_DGRAM, 0, pair), 0) << "errno " << errno;
    qb::io::socket generic(pair[0]);
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        Client client;
        client.transport() = qb::io::udp::socket(std::move(generic));
        client.start();
        ASSERT_EQ(::close(pair[1]), 0) << "errno " << errno; // the other end is gone
        client << std::string_view("status");
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }))
            << "the object was never told the other end is gone, dropped " << client.dropped_writes();
        EXPECT_EQ(client.disconnected_events, 1u);
        EXPECT_EQ(client.dropped_writes(), 0u);
#if defined(__linux__)
        EXPECT_EQ(client.system_error(), ECONNREFUSED);
#else
        EXPECT_EQ(client.system_error(), ECONNRESET);
#endif
    }
}
#endif

#ifndef _WIN32
/// A duplex datagram client that records what it is told at its end, that can answer what it reads and end itself
/// there (`disconnect()` from its handler), and can be given a fresh protocol (a drain marks the one in place for good).
class EndingClient : public qb::io::async::udp::client<EndingClient> {
public:
    using Protocol = WholeDatagram<EndingClient>;

    std::vector<std::string> received;
    std::size_t              disconnected_events = 0;
    int                      told_reason         = -99;
    int                      told_error          = -1;
    bool                     answer_and_end      = false;
    bool                     end_in_handler      = false; ///< `disconnect()` from the handler, nothing answered

    void
    on(Protocol::message &&msg) {
        received.push_back(std::move(msg.payload));
        if (answer_and_end) {
            *this << std::string_view("ack");
            this->disconnect();
        } else if (end_in_handler)
            this->disconnect();
    }
    void
    on(qb::io::async::event::disconnected &&e) {
        ++disconnected_events;
        told_reason = e.reason;
        told_error  = e.error_code.value();
    }
    /// What libev's fd_kill() does to the watcher of a descriptor its backend refused.
    void
    killed_as_fd_kill_does() noexcept {
        qb::io::test::plant_the_loops_kill(this->_async_event);
    }
};

/// The error a connected AF_UNIX socket's send through the association answers once its peer is gone.
#if defined(__linux__)
inline constexpr int kPeerGoneOnSend = ECONNREFUSED;
#else
inline constexpr int kPeerGoneOnSend = ECONNRESET;
#endif

/// A connected UDP datagram client, its socket shut for sending (its sends answer EPIPE) unless `refuse` is false, a
/// datagram queued and `close_after_deliver()` called -- its watcher killed as fd_kill() does if `killed`: what it
/// ends with, and its socket after the end.
void
a_drain_ends(bool refuse, bool killed, int expected_error) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        qb::io::socket generic;
        ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
        ASSERT_EQ(generic.connect(loopback_of(peer)), 0) << "errno " << errno;
        EndingClient client;
        client.transport() = qb::io::udp::socket(std::move(generic));
        client.start();
        if (refuse) {
            ASSERT_EQ(::shutdown(client.transport().native_handle(), SHUT_WR), 0) << "errno " << errno;
        }
        client << std::string_view("last");
        client.close_after_deliver();
        if (killed)
            client.killed_as_fd_kill_does();
        qb::io::socket::set_last_errno(EDOM); // what a stale last error would read
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 2000ms)) << "the drain never ended";
        EXPECT_EQ(client.disconnected_events, 1u);
        EXPECT_EQ(client.told_reason, 0);
        EXPECT_EQ(client.told_error, expected_error) << "the end was told another error";
        EXPECT_EQ(client.system_error(), expected_error);
        EXPECT_EQ(client.transport().native_handle(), qb::io::invalid_socket)
            << "the socket the system refused was kept for a restart, which would send nothing";
    }
    qb::io::async::listener::current.clear();
}

// A `close_after_deliver()` drain whose write the socket refuses for good (shut for sending: EPIPE) is told that error,
// and its socket is closed, as at every end a socket error makes (it was told a clean end
// -- reason 0, no error -- with the datagram still queued, and kept the socket, which refuses every send: started
// again, each send failed for good, the object never told; 3.3.0 told the same clean end).
TEST(UdpDatagramOwnErrors, ADrainWhoseWriteTheSocketRefusesIsToldThatErrorAndClosesItsSocket) {
    a_drain_ends(true, false, EPIPE);
}

// The same with its loop's kill in that dispatch: the failed write's own error is told, never the kill's (its
// ENOMEM, "a descriptor the backend could not watch", replaced EPIPE).
TEST(UdpDatagramOwnErrors, AKillUnderADrainWhoseWriteFailsKeepsTheWritesOwnError) {
    a_drain_ends(true, true, EPIPE);
}

// A kill under a drain whose write succeeds: the kill's error, and the socket closed as at every kill (the
// drain "ended itself" and kept the descriptor its backend could not watch, for a restart).
TEST(UdpDatagramOwnErrors, AKillUnderADrainClosesItsSocket) {
    a_drain_ends(false, true, kKilledWatcherError);
}
#endif

#if !defined(_WIN32) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// A client that answers its server's goodbye and ends itself (`disconnect()` from its handler) in the dispatch whose
// write meets that server's end: its socket is closed -- the system refused it for good, whoever ended the object --,
// and the error is told beside the client's own reason (it was told its reason
// alone, no error, and kept a socket the system had disconnected; started again on it, each send was dropped for
// ever, never told).
TEST(UdpDatagramOwnErrors, AnObjectThatEndsItselfInTheDispatchWhoseWriteMeetsItsPeersEndClosesItsSocket) {
    const unix_path server_path{"bye-server"};
    const unix_path own_path{"bye-client"};
    auto            server = std::make_unique<qb::io::transport::udp>();
    ASSERT_TRUE(server->transport().init(AF_UNIX));
    ASSERT_EQ(server->transport().bind(server_path.endpoint()), 0) << "errno " << errno;
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.bind(own_path.endpoint()), 0) << "errno " << errno;
    ASSERT_EQ(generic.connect(server_path.endpoint()), 0) << "errno " << errno;
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        EndingClient client;
        client.transport() = qb::io::udp::socket(std::move(generic));
        client.start();
        client << std::string_view("hello");
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 0; }));
        ASSERT_EQ(datagram_within(*server, 1000ms), "hello");
        client.answer_and_end = true;
        ASSERT_NE(server->publish_to(server->getSource(), "bye", 3), nullptr);
        ASSERT_EQ(server->write(), 3) << "error " << qb::io::socket::get_last_errno();
        server.reset(); // the server exits, its goodbye in the client's queue
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 2000ms)) << "the client never ended";
        EXPECT_EQ(client.received, std::vector<std::string>{"bye"});
        EXPECT_EQ(client.disconnected_events, 1u);
        EXPECT_EQ(client.told_reason, 1) << "the client's own reason was not the one told";
        EXPECT_EQ(client.told_error, kPeerGoneOnSend) << "the refusal of its answer was not told";
        EXPECT_EQ(client.transport().native_handle(), qb::io::invalid_socket)
            << "the socket the system disconnected was kept for a restart, which would send nothing";
    }
}

// A drain whose write meets its connected peer's end is told that end and closes its socket (it was told a clean
// end with its datagram queued, and kept the socket).
TEST(UdpDatagramOwnErrors, ADrainWhoseWriteMeetsItsPeersEndIsToldThatEndAndClosesItsSocket) {
    const unix_path server_path{"drain-server"};
    const unix_path own_path{"drain-client"};
    auto            server = std::make_unique<qb::io::transport::udp>();
    ASSERT_TRUE(server->transport().init(AF_UNIX));
    ASSERT_EQ(server->transport().bind(server_path.endpoint()), 0) << "errno " << errno;
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.bind(own_path.endpoint()), 0) << "errno " << errno;
    ASSERT_EQ(generic.connect(server_path.endpoint()), 0) << "errno " << errno;
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        EndingClient client;
        client.transport() = qb::io::udp::socket(std::move(generic));
        client.start();
        client << std::string_view("before");
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 0; }));
        ASSERT_EQ(datagram_within(*server, 1000ms), "before");
        server.reset(); // the server exits
        client << std::string_view("bye");
        client.close_after_deliver();
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 2000ms)) << "the drain never ended";
        EXPECT_EQ(client.disconnected_events, 1u);
        EXPECT_EQ(client.told_reason, 0);
        EXPECT_EQ(client.told_error, kPeerGoneOnSend) << "the peer's end, met by the drain's write, was told as a clean end";
        EXPECT_EQ(client.transport().native_handle(), qb::io::invalid_socket) << "the socket the system disconnected was kept";
    }
}
#endif

#ifndef _WIN32
// A duplex object (`async::io<>`) whose loop killed its watcher in the dispatch where its handler ends it
// (`disconnect()`, nothing answered): the kill's error is told beside the handler's reason, and the socket is closed
// (no case held io<>'s kill under a reason -- a mutant that left it unread passed every case --;
// before this fix the object told the reason alone and kept the socket its loop killed the watcher of).
TEST(UdpDatagramOwnErrors, AKillUnderADuplexObjectWhoseHandlerEndsItClosesItsSocket) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        EndingClient object;
        object.end_in_handler = true;
        ASSERT_TRUE(object.transport().init(AF_INET));
        ASSERT_EQ(object.transport().bind(qb::io::endpoint().as_in("127.0.0.1", 0)), 0) << "errno " << errno;
        object.start();
        const auto to = qb::io::endpoint().as_in("127.0.0.1", object.transport().local_endpoint().port());
        ASSERT_NE(peer.publish_to(to, "ask", 3), nullptr);
        ASSERT_EQ(peer.write(), 3) << "error " << qb::io::socket::get_last_errno();
        ASSERT_GT(qb::io::socket::handle_read_ready(object.transport().native_handle(), qb::duration(std::chrono::seconds(1))), 0);
        object.killed_as_fd_kill_does(); // the datagram waits: the kill's dispatch reads it, and the handler ends the object
        EXPECT_TRUE(pump_until([&] { return object.disconnected_events > 0; }, 1000ms)) << "the object never ended";
        EXPECT_EQ(object.received, std::vector<std::string>{"ask"}) << "the kill's dispatch read nothing: the case tests nothing";
        EXPECT_EQ(object.disconnected_events, 1u);
        EXPECT_EQ(object.told_reason, 1) << "the handler's own reason was not the one told";
        EXPECT_EQ(object.system_error(), kKilledWatcherError) << "the kill under the handler's reason was not read";
        EXPECT_EQ(object.transport().native_handle(), qb::io::invalid_socket) << "the socket its loop killed the watcher of was kept";
    }
    qb::io::async::listener::current.clear();
}

// The one rule lives in the async base, so it holds on a STREAM object too. A TCP client
// (`async::io<>` over `transport::tcp`) that records what it is told at its end, and can answer a line and end itself
// there.
class StreamEndingClient : public qb::io::use<StreamEndingClient>::tcp::client<> {
public:
    using Protocol = qb::protocol::text::command<StreamEndingClient>;

    std::size_t received            = 0;
    std::size_t disconnected_events = 0;
    std::size_t eos_events          = 0;
    int         told_reason         = -99;
    int         told_error          = -1;
    bool        answer_and_end      = false;
    bool        answer              = false; ///< the handler queues "ack" and goes on

    StreamEndingClient() {
        this->template switch_protocol<Protocol>(*this);
    }
    void
    on(qb::io::async::event::eos &&) {
        ++eos_events;
    }
    void
    on(Protocol::message &&) {
        ++received;
        if (answer_and_end) {
            *this << "ack\n";
            this->disconnect();
        } else if (answer)
            *this << "ack\n";
    }
    void
    on(qb::io::async::event::disconnected &&e) {
        ++disconnected_events;
        told_reason = e.reason;
        told_error  = e.error_code.value();
    }
    /// What libev's fd_kill() does to the watcher of a descriptor its backend refused.
    void
    killed_as_fd_kill_does() noexcept {
        qb::io::test::plant_the_loops_kill(this->_async_event);
    }
};

/// A TCP listening socket on the loopback, raw POSIX: the peer of a `StreamEndingClient`.
struct LoopbackListener {
    int            fd   = ::socket(AF_INET, SOCK_STREAM, 0);
    unsigned short port = 0;

    LoopbackListener() {
        sockaddr_in address{};
        address.sin_family      = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t size          = sizeof(address);
        if (fd >= 0 && ::bind(fd, reinterpret_cast<sockaddr *>(&address), size) == 0 && ::listen(fd, 4) == 0
            && ::getsockname(fd, reinterpret_cast<sockaddr *>(&address), &size) == 0)
            port = ntohs(address.sin_port);
    }
    ~LoopbackListener() {
        if (fd >= 0)
            ::close(fd);
    }
    LoopbackListener(LoopbackListener const &)            = delete;
    LoopbackListener &operator=(LoopbackListener const &) = delete;

    /// Connects `client` and answers the connection this listener accepted for it (-1: none).
    [[nodiscard]] int
    connected(StreamEndingClient &client) const {
        if (client.transport().connect(qb::io::endpoint().as_in("127.0.0.1", port)) != 0)
            return -1;
        return ::accept(fd, nullptr, nullptr);
    }
};

// A stream read that fails for the socket -- the peer reset the connection: ECONNRESET -- in the dispatch where the
// loop killed the watcher is told the READ's own error, as with no kill (with the
// kill tested first, the reset was told ENOMEM, "Cannot allocate memory"; 3.3.0 told the read's). The first
// client, with no kill, pins what the read answers on this host.
TEST(UdpDatagramOwnErrors, AStreamReadThatFailsUnderTheLoopsKillIsToldTheReadsOwnError) {
    qb::io::async::init();
    {
        LoopbackListener listener;
        ASSERT_NE(listener.port, 0) << "errno " << errno;
        for (const bool killed : {false, true}) {
            StreamEndingClient client;
            const int          accepted = listener.connected(client);
            ASSERT_GE(accepted, 0) << "errno " << errno;
            client.start();
            pump_for(20ms);
            const linger reset{1, 0};
            ASSERT_EQ(::setsockopt(accepted, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset)), 0) << "errno " << errno;
            ASSERT_EQ(::close(accepted), 0) << "errno " << errno; // a reset
            ASSERT_GT(qb::io::socket::handle_read_ready(client.transport().native_handle(), qb::duration(std::chrono::seconds(1))), 0);
            if (killed)
                client.killed_as_fd_kill_does(); // the reset waits, the loop not run since: the kill's dispatch reads it
            EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 1000ms)) << "never ended, killed " << killed;
            EXPECT_EQ(client.told_reason, 0);
            EXPECT_EQ(client.system_error(), ECONNRESET) << (killed ? "the failed read's own error was replaced by the kill's"
                                                                    : "this host's read of a reset is not ECONNRESET: the case proves nothing");
        }
    }
    qb::io::async::listener::current.clear();
}

// A stream's end -- the peer's FIN, a read of 0 -- in the dispatch where the loop killed the watcher is the stream's end:
// told clean, reason 0 and no error, as with no kill, as 3.3.0 told it, the socket closed; and a stale
// error some earlier call left is never told (kept and held -- before this fix, the kill's ENOMEM was told).
TEST(UdpDatagramOwnErrors, AStreamsEndUnderTheLoopsKillIsToldACleanEnd) {
    qb::io::async::init();
    {
        LoopbackListener listener;
        ASSERT_NE(listener.port, 0) << "errno " << errno;
        for (const bool killed : {false, true}) {
            StreamEndingClient client;
            const int          accepted = listener.connected(client);
            ASSERT_GE(accepted, 0) << "errno " << errno;
            client.start();
            pump_for(20ms);
            ASSERT_EQ(::close(accepted), 0) << "errno " << errno; // a clean end: the peer's FIN
            ASSERT_GT(qb::io::socket::handle_read_ready(client.transport().native_handle(), qb::duration(std::chrono::seconds(1))), 0);
            errno = EXDEV; // what an earlier, unrelated call left: never told
            if (killed)
                client.killed_as_fd_kill_does();
            EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 1000ms)) << "never ended, killed " << killed;
            EXPECT_EQ(client.told_reason, 0);
            EXPECT_EQ(client.told_error, 0) << (killed ? "the stream's end under the kill was told an error"
                                                       : "the stream's end was told an error");
            EXPECT_FALSE(client.transport().is_open());
        }
    }
    qb::io::async::listener::current.clear();
}

// An idle stream object -- nothing to read, nothing queued -- whose watcher its loop kills is told the kill's error and
// NO `event::eos`: nothing was written (the kill's writability ran the write half, which told
// `eos` for an empty queue, then the end; before a killed watcher ended its object, nothing was told).
TEST(UdpDatagramOwnErrors, AnIdleStreamObjectTheLoopKillsIsToldNoEos) {
    qb::io::async::init();
    {
        LoopbackListener   listener;
        StreamEndingClient client;
        const int          accepted = listener.connected(client);
        ASSERT_GE(accepted, 0) << "errno " << errno;
        client.start();
        pump_for(20ms);
        client.killed_as_fd_kill_does();
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 1000ms)) << "the object never ended";
        EXPECT_EQ(client.eos_events, 0u) << "an eos was told for a queue that held nothing";
        EXPECT_EQ(client.told_reason, 0);
        EXPECT_EQ(client.told_error, kKilledWatcherError);
        EXPECT_FALSE(client.transport().is_open());
        ::close(accepted);
    }
    qb::io::async::listener::current.clear();
}

// A kill whose read delivers a message, its handler queuing nothing, is told no `event::eos` -- nothing was written --,
// then the kill's error; its twin, the handler queuing an answer: the answer written, ONE `eos`, then the kill's error
// (the kill's writability ran the write half, which told `eos` for an empty queue). The test sits
// where the write half is called, on the kill's error bit.
TEST(UdpDatagramOwnErrors, AKillWhoseReadDeliversIsToldEosOnlyForWhatItsHandlerQueued) {
    qb::io::async::init();
    {
        LoopbackListener listener;
        ASSERT_NE(listener.port, 0) << "errno " << errno;
        for (const bool answer : {false, true}) {
            StreamEndingClient client;
            client.answer      = answer;
            const int accepted = listener.connected(client);
            ASSERT_GE(accepted, 0) << "errno " << errno;
            client.start();
            pump_for(20ms);
            ASSERT_EQ(::send(accepted, "x\n", 2, 0), 2) << "errno " << errno;
            ASSERT_GT(qb::io::socket::handle_read_ready(client.transport().native_handle(), qb::duration(std::chrono::seconds(1))), 0);
            client.killed_as_fd_kill_does(); // the message waits: the kill's dispatch reads it
            EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 1000ms)) << "never ended, answer " << answer;
            EXPECT_EQ(client.received, 1u) << "the kill's dispatch read nothing: the case tests nothing";
            EXPECT_EQ(client.eos_events, answer ? 1u : 0u)
                << (answer ? "the answer written was not told" : "an eos was told for nothing written");
            EXPECT_EQ(client.told_reason, 0);
            EXPECT_EQ(client.told_error, kKilledWatcherError);
            EXPECT_FALSE(client.transport().is_open());
            if (answer) {
                char got[8] = {};
                ASSERT_GT(qb::io::socket::handle_read_ready(accepted, qb::duration(std::chrono::seconds(1))), 0);
                EXPECT_EQ(::recv(accepted, got, sizeof(got), 0), 4) << "the answer was not written";
                EXPECT_EQ(std::string_view(got, 4), "ack\n");
            }
            ::close(accepted);
        }
    }
    qb::io::async::listener::current.clear();
}

// A stream drain whose write the socket refuses (shut for sending: EPIPE) is told that error, never a clean end: it did
// not deliver (the rule lives in the async base and holds on every transport; 3.3.0 and
// the tree before this fix told reason 0 and no error, the line still queued).
TEST(UdpDatagramOwnErrors, AStreamDrainWhoseWriteIsRefusedIsToldTheWritesErrorNotACleanEnd) {
    qb::io::async::init();
    {
        LoopbackListener   listener;
        StreamEndingClient client;
        const int          accepted = listener.connected(client);
        ASSERT_GE(accepted, 0) << "errno " << errno;
        client.start();
        pump_for(20ms);
        ASSERT_EQ(::shutdown(client.transport().native_handle(), SHUT_WR), 0) << "errno " << errno;
        client << "bye\n";
        client.close_after_deliver();
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 2000ms)) << "the drain never ended";
        EXPECT_EQ(client.disconnected_events, 1u);
        EXPECT_EQ(client.told_reason, 0);
        EXPECT_EQ(client.told_error, EPIPE) << "a drain whose write was refused was told a clean end";
        EXPECT_FALSE(client.transport().is_open());
        ::close(accepted);
    }
    qb::io::async::listener::current.clear();
}

// A stream object that answers and ends itself (`disconnect()` from its handler) in the dispatch whose write the socket
// refuses is told its reason AND that error (told its reason alone before, as in 3.3.0).
TEST(UdpDatagramOwnErrors, AStreamObjectThatAnswersAndEndsItselfIsToldTheRefusalOfItsAnswer) {
    qb::io::async::init();
    {
        LoopbackListener   listener;
        StreamEndingClient client;
        client.answer_and_end = true;
        const int accepted    = listener.connected(client);
        ASSERT_GE(accepted, 0) << "errno " << errno;
        client.start();
        pump_for(20ms);
        ASSERT_EQ(::shutdown(client.transport().native_handle(), SHUT_WR), 0) << "errno " << errno;
        ASSERT_EQ(::send(accepted, "ask\n", 4, 0), 4) << "errno " << errno;
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 2000ms)) << "the client never ended";
        EXPECT_EQ(client.received, 1u);
        EXPECT_EQ(client.told_reason, 1) << "the client's own reason was not the one told";
        EXPECT_EQ(client.told_error, EPIPE) << "the refusal of its answer was not told";
        EXPECT_FALSE(client.transport().is_open());
        ::close(accepted);
    }
    qb::io::async::listener::current.clear();
}
#endif

#if !defined(_WIN32) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// The same for a datagram read: a client connected to an AF_UNIX server that exited reads ECONNRESET on macOS -- the
// read fails for the socket --, and the loop's kill in that dispatch does not replace it (it was
// told ENOMEM). Linux's read meets no error -- the server's end is told at the next send, ECONNREFUSED --: the dispatch
// would block, and ends with the kill's own error (measured on the CI rows). Named for what it holds on both:
// the read's error where the read fails, else the kill's.
TEST(UdpDatagramOwnErrors, AKilledClientOfAnExitedAfUnixServerIsToldItsReadsErrorElseTheKills) {
    const unix_path server_path{"killed-read-server"};
    const unix_path own_path{"killed-read-client"};
    auto            server = std::make_unique<qb::io::transport::udp>();
    ASSERT_TRUE(server->transport().init(AF_UNIX));
    ASSERT_EQ(server->transport().bind(server_path.endpoint()), 0) << "errno " << errno;
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.bind(own_path.endpoint()), 0) << "errno " << errno;
    ASSERT_EQ(generic.connect(server_path.endpoint()), 0) << "errno " << errno;
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        EndingClient client;
        client.transport() = qb::io::udp::socket(std::move(generic));
        client.start();
        pump_for(10ms);
        server.reset(); // the server exits
        client.killed_as_fd_kill_does();
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 1000ms)) << "the client never ended";
#if defined(__APPLE__)
        EXPECT_EQ(client.system_error(), ECONNRESET) << "the failed read's own error was replaced by the kill's";
#else
        EXPECT_EQ(client.system_error(), kKilledWatcherError);
#endif
        EXPECT_EQ(client.transport().native_handle(), qb::io::invalid_socket);
    }
}
#endif

#if !defined(_WIN32) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// A socket connected behind the object -- its peer unknown to it -- ends the object at its first send once that peer
// is gone (Linux answers that send ECONNREFUSED through the association, and it was one
// datagram's: the object ended only at the ENOTCONN of a second send). And an object whose peer ended it closes its
// socket, as in 3.3.0: a datagram socket is kept only by an object that ended itself on a socket nothing refused --
// the cases on a drain and on a `disconnect()` answer hold the rest. macOS answers ECONNRESET
// (measured).
TEST(UdpDatagramOwnErrors, AnObjectConnectedBehindItsBackEndsAtItsFirstSendOnceItsPeerIsGoneAndClosesItsSocket) {
    const unix_path server_path{"behind-server"};
    const unix_path own_path{"behind-client"};
    auto            server = std::make_unique<qb::io::transport::udp>();
    ASSERT_TRUE(server->transport().init(AF_UNIX));
    ASSERT_EQ(server->transport().bind(server_path.endpoint()), 0) << "errno " << errno;
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.bind(own_path.endpoint()), 0) << "errno " << errno;
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        Client client;
        client.transport() = qb::io::udp::socket(std::move(generic)); // adopted unconnected: no peer known
        const auto to      = server_path.endpoint();
        ASSERT_EQ(::connect(client.transport().native_handle(), &to.sa_, to.len()), 0) << "errno " << errno; // behind it
        client.start();
        server.reset();                     // the server exits
        client << std::string_view("gone"); // no destination: the peer, gone
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }))
            << "the object was never told its peer is gone, dropped " << client.dropped_writes();
        EXPECT_EQ(client.disconnected_events, 1u);
        EXPECT_EQ(client.dropped_writes(), 0u);
#if defined(__linux__)
        EXPECT_EQ(client.system_error(), ECONNREFUSED);
#else
        EXPECT_EQ(client.system_error(), ECONNRESET);
#endif
        EXPECT_EQ(client.transport().native_handle(), qb::io::invalid_socket) << "the socket its peer ended was kept";
    }
}
#endif

#ifndef _WIN32
// A connected UDP object whose sends meet the ICMP report of an earlier datagram -- a port unreachable, ECONNREFUSED --
// drops that datagram and goes on: on an IP socket that report is transient, never its peer's end; only an AF_UNIX
// socket's is. Write-only: a read would take the report first.
TEST(UdpDatagramOwnErrors, AConnectedUdpObjectGoesOnPastThePortUnreachableItsSendsMeet) {
    const auto closed = closed_port_v4();
    ASSERT_NE(closed, 0);
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(qb::io::endpoint().as_in("127.0.0.1", closed)), 0) << "errno " << errno;
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        OutputOnly writer;
        writer.transport() = qb::io::udp::socket(std::move(generic));
        writer.start();
        for (int i = 0; i < 40 && writer.dropped_writes() < 2u && writer.disconnected_events == 0; ++i) {
            writer << std::string_view("x");
            EXPECT_TRUE(pump_until([&] { return writer.pendingWrite() == 0u || writer.disconnected_events > 0; }));
            pump_for(50ms); // the report of that datagram comes back
        }
        EXPECT_EQ(writer.disconnected_events, 0u) << "a port unreachable ended the object, error " << writer.system_error();
        // An assertion where its two siblings skip: this case is the only one a mutant that ends the object at an IP
        // socket's ECONNREFUSED meets -- a skip would hide it.
        EXPECT_GE(writer.dropped_writes(), 1u)
            << "THIS HOST answered no port unreachable for a closed loopback port within 40 sends 50 ms apart: the case "
               "proves nothing here, and fails rather than skips";
    }
}
#endif

#if defined(__linux__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// On Linux an AF_UNIX DESTINATION that shut its receiving side answers EPIPE too (measured, Linux 7.0, from a connected
// socket and from an unconnected one): a
// datagram NAMED to it, from a socket connected to another peer, is that destination's -- dropped, the object going on
// and its peer served (a rule that ended a connected socket's object at any EPIPE ended it when one other socket
// refused a datagram; red by reading). Linux-only: a connected socket of macOS refuses any destination named (EISCONN).
TEST(UdpDatagramOwnErrors, AConnectedAfUnixObjectGoesOnWhenADestinationItNamedShutItsReceivingSide) {
    const unix_path        peer_path{"named-peer"};
    const unix_path        own_path{"named-own"};
    const unix_path        other_path{"named-other"};
    qb::io::transport::udp peer;
    ASSERT_TRUE(peer.transport().init(AF_UNIX));
    ASSERT_EQ(peer.transport().bind(peer_path.endpoint()), 0) << "errno " << errno;
    qb::io::transport::udp other;
    ASSERT_TRUE(other.transport().init(AF_UNIX));
    ASSERT_EQ(other.transport().bind(other_path.endpoint()), 0) << "errno " << errno;
    ASSERT_EQ(::shutdown(other.transport().native_handle(), SHUT_RD), 0) << "errno " << errno;
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.bind(own_path.endpoint()), 0) << "errno " << errno;
    ASSERT_EQ(generic.connect(peer_path.endpoint()), 0) << "errno " << errno;
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        Client client;
        client.transport() = qb::io::udp::socket(std::move(generic));
        client.start();
        client.publish_to(qb::io::transport::udp::identity{other_path.endpoint()}, "x", 1);
        client << std::string_view("y"); // no destination: the peer
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 0; }));
        EXPECT_EQ(client.disconnected_events, 0u) << "one destination's refusal ended the object, error " << client.system_error();
        EXPECT_EQ(client.dropped_writes(), 1u) << "the datagram its destination refused is not dropped and counted";
        EXPECT_EQ(datagram_within(peer, 1000ms), "y") << "the object's peer was not served";
    }
}

#endif

#if !defined(_WIN32) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// A datagram a connected AF_UNIX object names to ANOTHER destination, gone -- its socket closed, its path left --, is
// that destination's: dropped, the object going on and its peer served. Linux answers it ECONNREFUSED, as the peer's
// own death (measured, Linux 7.0): only a refusal through the association -- the peer's -- ends the object, never one
// of a destination named; macOS refuses any destination named on a connected socket (EISCONN), dropped the same.
TEST(UdpDatagramOwnErrors, AConnectedAfUnixObjectGoesOnWhenADestinationItNamedIsGone) {
    const unix_path        peer_path{"gone-other-peer"};
    const unix_path        own_path{"gone-other-own"};
    const unix_path        other_path{"gone-other"};
    qb::io::transport::udp peer;
    ASSERT_TRUE(peer.transport().init(AF_UNIX));
    ASSERT_EQ(peer.transport().bind(peer_path.endpoint()), 0) << "errno " << errno;
    {
        qb::io::udp::socket other;
        ASSERT_EQ(other.bind_un(other_path.path), 0) << "errno " << errno;
    } // closed: its path is left, with no socket behind it
    ASSERT_TRUE(std::filesystem::exists(other_path.path)) << "the closed socket's path is gone: the case's premise moved";
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.bind(own_path.endpoint()), 0) << "errno " << errno;
    ASSERT_EQ(generic.connect(peer_path.endpoint()), 0) << "errno " << errno;
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        Client client;
        client.transport() = qb::io::udp::socket(std::move(generic));
        client.start();
        client.publish_to(qb::io::transport::udp::identity{other_path.endpoint()}, "x", 1);
        client << std::string_view("y"); // no destination: the peer
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 0; }));
        EXPECT_EQ(client.disconnected_events, 0u) << "a destination's refusal ended the object, error " << client.system_error();
        EXPECT_EQ(client.dropped_writes(), 1u) << "the datagram its destination refused is not dropped and counted";
        EXPECT_EQ(datagram_within(peer, 1000ms), "y") << "the object's peer was not served";
    }
}
#endif

#if defined(__linux__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// Its twin: the PEER the socket is connected to shut its receiving side -- every send to it is refused for good, unnamed
// or named to it (EPIPE both, measured on Linux 7.0): the object ends, as in 3.3 (Linux-only by the shape above; macOS:
// the socket pair cases). Red in CI, on its six Linux rows, and not for the kernel: the datagram
// was queued by `publish_to()`, which asks nothing of the loop, and never written (replayed: 0 writes in
// 500 ms, then, once a publish asked, the end with EPIPE).
TEST(UdpDatagramOwnErrors, AConnectedAfUnixObjectWhosePeerShutItsReceivingSideEnds) {
    const unix_path        peer_path{"shut-peer"};
    const unix_path        own_path{"shut-own"};
    qb::io::transport::udp peer;
    ASSERT_TRUE(peer.transport().init(AF_UNIX));
    ASSERT_EQ(peer.transport().bind(peer_path.endpoint()), 0) << "errno " << errno;
    ASSERT_EQ(::shutdown(peer.transport().native_handle(), SHUT_RD), 0) << "errno " << errno;
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.bind(own_path.endpoint()), 0) << "errno " << errno;
    ASSERT_EQ(generic.connect(peer_path.endpoint()), 0) << "errno " << errno;
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        Client client;
        client.transport() = qb::io::udp::socket(std::move(generic));
        client.start();
        client.publish_to(qb::io::transport::udp::identity{peer_path.endpoint()}, "x", 1); // named to the peer
        client.ready_to_write(); // publish_to() asks nothing of the loop (without this call: never written, below)
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 2000ms))
            << "the object never ended: a send its peer refused for good was dropped, dropped " << client.dropped_writes();
        EXPECT_EQ(client.disconnected_events, 1u);
        EXPECT_EQ(client.system_error(), EPIPE);
        EXPECT_EQ(client.dropped_writes(), 0u);
    }
}
#endif

#if !defined(_WIN32) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// A client that READ its server's answer names it -- the source of what it read is its reply target -- and ends when
// that server exits: the datagram named to the peer the socket was adopted connected to goes
// through the association, unnamed, and the dead peer answers ECONNREFUSED (measured, Linux 7.0). Sent by name it met
// ECONNREFUSED too, and ENOENT once the path was unlinked: each was dropped for ever (red before, by raw
// sends), where 3.3.0 ended at the first. macOS: the connected socket refuses a name (EISCONN), `udp::socket::write()`
// sends it unnamed, and the dead peer answers ECONNRESET (measured): it ended there, and does.
TEST(UdpDatagramOwnErrors, AClientThatReadItsServersAnswerEndsWhenTheServerExits) {
    const unix_path server_path{"answered-server"};
    const unix_path own_path{"answered-client"};
    auto            server = std::make_unique<qb::io::transport::udp>();
    ASSERT_TRUE(server->transport().init(AF_UNIX));
    ASSERT_EQ(server->transport().bind(server_path.endpoint()), 0) << "errno " << errno;
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.bind(own_path.endpoint()), 0) << "errno " << errno;
    ASSERT_EQ(generic.connect(server_path.endpoint()), 0) << "errno " << errno;
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        Client client;
        client.transport() = std::move(generic); // `udp::socket::operator=(io::socket &&)`: the peer read there too
        client.start();
        client << std::string_view("ask"); // no destination: the server
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 0; }));
        ASSERT_EQ(datagram_within(*server, 1000ms), "ask");
        ASSERT_NE(server->publish_to(server->getSource(), "ans", 3), nullptr);
        ASSERT_EQ(server->write(), 3) << "error " << qb::io::socket::get_last_errno();
        ASSERT_TRUE(pump_until([&] { return !client.received.empty() || client.disconnected_events > 0; }, 1000ms));
        server.reset();                      // the server exits, its path left
        client << std::string_view("again"); // named: to the source of what it read
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 2000ms))
            << "the client never ended: each send to its server, gone, was dropped, dropped " << client.dropped_writes();
        EXPECT_EQ(client.disconnected_events, 1u);
#if defined(__linux__)
        EXPECT_EQ(client.system_error(), ECONNREFUSED);
#else
        EXPECT_EQ(client.system_error(), ECONNRESET);
#endif
        EXPECT_EQ(client.dropped_writes(), 0u);
    }
}

// A client whose server restarted -- a server bound at its path again before the client sends -- ends at its next send.
// Sent by name, the datagram reached the
// new server, whose answers the kernel refused (EPERM: the client still connected to the one that exited), the client
// told nothing (measured, Linux 7.0). Now a datagram named to the peer the socket was adopted connected to goes through
// the association, unnamed: the dead peer answers ECONNREFUSED, and the object ends -- the new server receives nothing.
// macOS sends it unnamed too (EISCONN, `udp::socket::write()`) and answers ECONNRESET (measured). A case that
// pinned the former send as a limit was red in CI for its own sake: nothing ran the client's loop before the new
// server read (`client << x` only queues).
TEST(UdpDatagramOwnErrors, AClientWhoseServerRestartedEndsAtItsNextSend) {
    const unix_path server_path{"restarted-server"};
    const unix_path own_path{"restarted-client"};
    auto            server = std::make_unique<qb::io::transport::udp>();
    ASSERT_TRUE(server->transport().init(AF_UNIX));
    ASSERT_EQ(server->transport().bind(server_path.endpoint()), 0) << "errno " << errno;
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.bind(own_path.endpoint()), 0) << "errno " << errno;
    ASSERT_EQ(generic.connect(server_path.endpoint()), 0) << "errno " << errno;
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        Client client;
        client.transport() = qb::io::udp::socket(std::move(generic));
        client.start();
        client << std::string_view("ask");
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 0; }));
        ASSERT_EQ(datagram_within(*server, 1000ms), "ask");
        ASSERT_NE(server->publish_to(server->getSource(), "ans", 3), nullptr);
        ASSERT_EQ(server->write(), 3) << "error " << qb::io::socket::get_last_errno();
        ASSERT_TRUE(pump_until([&] { return !client.received.empty() || client.disconnected_events > 0; }, 1000ms));
        server.reset();
        std::error_code ec;
        std::filesystem::remove(server_path.path, ec);
        qb::io::transport::udp again;
        ASSERT_TRUE(again.transport().init(AF_UNIX));
        ASSERT_EQ(again.transport().bind(server_path.endpoint()), 0) << "errno " << errno;
        client << std::string_view("after"); // named: to the source of what it read, the path bound again
        EXPECT_TRUE(pump_until([&] { return client.disconnected_events > 0; }, 2000ms))
            << "the client was never told its server is gone, dropped " << client.dropped_writes();
        EXPECT_EQ(client.disconnected_events, 1u);
#if defined(__linux__)
        EXPECT_EQ(client.system_error(), ECONNREFUSED);
#else
        EXPECT_EQ(client.system_error(), ECONNRESET);
#endif
        EXPECT_EQ(client.dropped_writes(), 0u);
        EXPECT_EQ(datagram_within(again, 200ms), "<nothing>") << "the datagram left by name, to the server bound again";
    }
}
#endif

#ifndef _WIN32
#if !defined(_WIN32) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// A client connected to a server ALIVE whose path was unlinked still reaches it: an
// answer to what it read names the server's path, and goes through the association -- unnamed: on Linux because the
// socket was adopted connected to that peer, on macOS because a connected socket refuses a name (EISCONN) and
// `udp::socket::write()` sends it unnamed. A Linux rule that takes ENOENT -- the path gone -- for the peer gone
// ends the object (red there, by reading).
TEST(UdpDatagramOwnErrors, AConnectedClientWhoseServersPathWasUnlinkedStillReachesIt) {
    const unix_path        server_path{"unlinked-server"};
    const unix_path        own_path{"unlinked-client"};
    qb::io::transport::udp server;
    ASSERT_TRUE(server.transport().init(AF_UNIX));
    ASSERT_EQ(server.transport().bind(server_path.endpoint()), 0) << "errno " << errno;
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.bind(own_path.endpoint()), 0) << "errno " << errno;
    ASSERT_EQ(generic.connect(server_path.endpoint()), 0) << "errno " << errno;
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        Client client;
        client.transport() = qb::io::udp::socket(std::move(generic));
        client.start();
        client << std::string_view("ask");
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 0; }));
        ASSERT_EQ(datagram_within(server, 1000ms), "ask");
        ASSERT_NE(server.publish_to(server.getSource(), "ans", 3), nullptr);
        ASSERT_EQ(server.write(), 3) << "error " << qb::io::socket::get_last_errno();
        ASSERT_TRUE(pump_until([&] { return !client.received.empty() || client.disconnected_events > 0; }, 1000ms));
        ASSERT_EQ(::unlink(server_path.path.c_str()), 0) << "errno " << errno; // the server stays alive
        client << std::string_view("again");                                   // named: to the source of what it read, a path no longer there
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 0; }));
        EXPECT_EQ(client.disconnected_events, 0u) << "the client ended though its server is alive, error " << client.system_error();
        EXPECT_EQ(client.dropped_writes(), 0u);
        EXPECT_EQ(datagram_within(server, 1000ms), "again");
    }
}

// A socket opened again forgets the peer the one before it was made connected to (`udp::socket::init()`): a datagram
// named to that peer's path goes by name from the new socket, connected to nobody -- sent unnamed, Linux answers it
// ENOTCONN, and it was dropped. A pin on macOS, whose socket keeps no peer.
TEST(UdpDatagramOwnErrors, ASocketOpenedAgainForgetsThePeerOfTheOneBefore) {
    const unix_path        server_path{"forget-server"};
    const unix_path        own_path{"forget-client"};
    qb::io::transport::udp server;
    ASSERT_TRUE(server.transport().init(AF_UNIX));
    ASSERT_EQ(server.transport().bind(server_path.endpoint()), 0) << "errno " << errno;
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.bind(own_path.endpoint()), 0) << "errno " << errno;
    ASSERT_EQ(generic.connect(server_path.endpoint()), 0) << "errno " << errno;
    qb::io::async::init();
    const clears_the_listener when_the_case_ends;
    {
        Client client;
        client.transport() = qb::io::udp::socket(std::move(generic));
        client.transport().close();
        ASSERT_TRUE(client.transport().init(AF_UNIX));
        client.start();
        client.publish_to(qb::io::transport::udp::identity{server_path.endpoint()}, "named", 5);
        client.ready_to_write();
        EXPECT_TRUE(pump_until([&] { return client.pendingWrite() == 0u || client.disconnected_events > 0; }));
        EXPECT_EQ(client.disconnected_events, 0u) << "error " << client.system_error();
        EXPECT_EQ(client.dropped_writes(), 0u) << "the datagram named to the server did not leave by name";
        EXPECT_EQ(datagram_within(server, 1000ms), "named");
    }
}

// An `init()` of a socket that is still OPEN opens nothing: the descriptor is kept, connected to its peer, and so is
// the peer `udp::socket` knows for it -- a datagram named to that peer still goes through the association. Red before
// on Linux: the peer was forgotten and the descriptor kept, so the datagram went BY NAME, to whatever socket the path
// designates now -- another one bound there since --, and the peer, alive, read nothing. A pin on macOS, whose
// connected socket sends to its peer unnamed whatever `udp::socket` remembers.
TEST(UdpDatagramOwnErrors, AnInitOfASocketStillOpenKeepsThePeerOfTheDescriptorItKeeps) {
    const unix_path        server_path{"init-server"};
    const unix_path        own_path{"init-client"};
    qb::io::transport::udp server;
    ASSERT_TRUE(server.transport().init(AF_UNIX));
    ASSERT_EQ(server.transport().bind(server_path.endpoint()), 0) << "errno " << errno;
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.bind(own_path.endpoint()), 0) << "errno " << errno;
    ASSERT_EQ(generic.connect(server_path.endpoint()), 0) << "errno " << errno;
    qb::io::transport::udp client;
    client.transport() = qb::io::udp::socket(std::move(generic));
    ASSERT_EQ(client.transport().set_nonblocking(true), 0);
    const auto descriptor = client.transport().native_handle();
    ASSERT_TRUE(client.transport().init(AF_UNIX));
    ASSERT_EQ(client.transport().native_handle(), descriptor) << "init() of an open socket opened another: the case proves nothing";
    ASSERT_EQ(::unlink(server_path.path.c_str()), 0) << "errno " << errno; // the server stays alive
    qb::io::transport::udp other;                                          // and another socket takes its path
    ASSERT_TRUE(other.transport().init(AF_UNIX));
    ASSERT_EQ(other.transport().bind(server_path.endpoint()), 0) << "errno " << errno;
    ASSERT_NE(client.publish_to(qb::io::transport::udp::identity{server_path.endpoint()}, "named", 5), nullptr);
    EXPECT_EQ(client.write(), 5) << "error " << qb::io::socket::get_last_errno();
    EXPECT_EQ(datagram_within(server, 1000ms), "named") << "the datagram named to the peer did not go through the association";
    EXPECT_EQ(datagram_within(other, 200ms), "<nothing>") << "it went by name, to the socket bound at the peer's path since";
}
#endif

// A documented limit, pinned: qb never shuts down a datagram
// socket it KEEPS -- an object that ended itself (above) --, but closing any socket shuts it down first, as in 3.3.0:
// `qb::io::socket::close()` (and its destructor) and `udp::socket::disconnect()` -- which shuts it down and leaves it
// open, as 3.3.0 did. A shutdown reaches every holder of a shared descriptor (dup(), fork(), SCM_RIGHTS, a
// socket-activation manager), whose sends it then refuses. The way around: `close(QB_SD_NONE)`. Connected sockets:
// macOS takes the shutdown of a connected one alone.
TEST(UdpDatagramOwnErrors, ClosingASocketShutsItDownForEveryHolderOfItsDescriptorButWithQbSdNone) {
    qb::io::transport::udp peer;
    ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
    auto const to = loopback_of(peer);
    for (int how = 0; how < 3; ++how) {
        const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        ASSERT_GE(fd, 0) << "errno " << errno;
        ASSERT_EQ(::connect(fd, &to.sa_, to.len()), 0) << "errno " << errno;
        const int other = ::dup(fd);
        ASSERT_GE(other, 0) << "errno " << errno;
        char const *what = "";
        if (how == 0) {
            what = "a qb::io::socket destroyed";
            qb::io::socket generic;
            generic = fd;
        } else if (how == 1) {
            what = "a udp::socket's disconnect()";
            qb::io::socket generic;
            generic = fd;
            qb::io::udp::socket datagram(std::move(generic));
            EXPECT_EQ(datagram.disconnect(), 0) << "errno " << errno;
            EXPECT_TRUE(datagram.is_open()) << "disconnect() closed the socket: 3.3.0 shut it down and left it open";
            datagram.close(QB_SD_NONE);
        } else {
            what = "close(QB_SD_NONE)";
            qb::io::socket generic;
            generic = fd;
            generic.close(QB_SD_NONE);
        }
        if (how < 2) {
            EXPECT_EQ(::send(other, "x", 1, 0), -1) << what << " left the other holder's socket unshut: the limit no longer holds";
            EXPECT_EQ(errno, EPIPE) << what;
        } else {
            EXPECT_EQ(::send(other, "x", 1, 0), 1) << what << " shut the socket down for its other holder, errno " << errno;
            EXPECT_EQ(datagram_within(peer, 1000ms), "x");
            EXPECT_EQ(readable_now(other), 0) << what << " shut the socket down for receiving for its other holder";
        }
        ::close(other);
    }
}
#endif

// A datagram transport is neither copied nor moved. Its output proxy refers to the transport it was made in, and the
// write pass an async object asked of its loop refers to that object and to its watcher: a copy, or what a move left,
// would write through the other one. It never could be: its base's socket is not copied, and that base's own
// destructor leaves it no move -- a move read into it is one the compiler does not make, and this case holds on the
// tree that did not say so, on every system. The transport now says so itself, and the case pins it, should the base
// ever be given a move: no mutant of today's tree makes it red.
TEST(UdpDatagramOwnErrors, ADatagramTransportIsNeitherCopiedNorMoved) {
    using transport = qb::io::transport::udp;
    EXPECT_TRUE(std::is_default_constructible_v<transport>);
    EXPECT_FALSE(std::is_copy_constructible_v<transport>) << "a copy's output proxy writes into the transport it was copied from";
    EXPECT_FALSE(std::is_move_constructible_v<transport>) << "what a move leaves writes into the transport it was moved from";
    EXPECT_FALSE(std::is_copy_assignable_v<transport>);
    EXPECT_FALSE(std::is_move_assignable_v<transport>);
}

#endif // QB_DATAGRAM_CASES == 1
