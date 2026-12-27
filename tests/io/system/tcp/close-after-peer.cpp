/**
 * @file qb/tests/io/system/tcp/close-after-peer.cpp
 * @brief How a standalone qb-io object's connection ends when the object ends it (Huly QB-1270).
 *
 * In 3.3 a standalone object -- a client: no server owns it -- that ended its own connection shut its sending side
 * down and KEPT the half-closed descriptor until it was destroyed or connected again (Huly QB-1060). Nothing read
 * that socket any more: a peer that kept writing filled the two socket buffers and then blocked for ever, with no
 * error; and the close that came at last, with the peer's bytes unread, was a reset, which on Windows destroys what
 * the peer has received and not read yet -- the object's own last bytes, an HTTP/2 GOAWAY.
 *
 * Now the descriptor leaves the object in `dispose()` for its thread's loop (`detail::close_after_peer`), which sends
 * the FIN, reads and drops what the peer still sends, and closes on the first of: the peer's EOF, a socket error,
 * `linger()` (2 s by default) or 16 MiB dropped. `on(event::disconnected&&)` and `on(event::dispose&&)` run when they
 * ran; the transport is closed for the object from `dispose()` on, so it is destroyed or connected again at once.
 * A size guard of the io, or a `linger()` of zero, closes at once. An object destroyed while still connected, an
 * acceptor and a datagram object behave as before.
 *
 * The loop's side of the contract (a blocking `run()`, a thread that stops running its loop, the number handed out
 * again) is in close-after-peer-loop.cpp; TLS in close-after-peer-tls.cpp; a node that cannot be allocated in
 * close-after-peer-alloc.cpp; server sessions in session-close-after-peer.cpp; a descriptor limit in
 * close-after-peer-posix.cpp.
 *
 * And the close is the same over a unix-domain stream socket (qbm-redis and qbm-pgsql connect over them): the peer
 * reads what was sent, then EOF; what it still writes is read and dropped; the descriptor closes when the peer
 * closes, or at `linger()` against a silent one.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup IO
 */

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <future>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/async/lingering_close.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>

#include "../../shared/close_after_peer_support.h"
#include "../../shared/unix_socket_path.h"

using namespace std::chrono_literals;

namespace close_after_peer_test {

using namespace qb::io::test::close_after_peer;

/// A standalone acceptor: a listening socket has no stream to end.
class Acceptor : public qb::io::use<Acceptor>::tcp::acceptor {
public:
    std::size_t disconnected_events = 0;

    void
    on(qb::io::tcp::socket &&socket) {
        socket.disconnect();
    }

    void
    on(qb::io::async::event::disconnected &&) {
        ++disconnected_events;
    }
};

/// A standalone datagram object: no stream either.
class Datagram : public qb::io::async::udp::client<Datagram> {
public:
    std::size_t disconnected_events = 0;

    void
    on(qb::io::async::event::disconnected &&) {
        ++disconnected_events;
    }
};

/// The octets `socket` has received and not given yet, or -1.
std::ptrdiff_t
readable_now(qb::io::tcp::socket const &socket) {
#ifdef _WIN32
    u_long held = 0;
#else
    int held = 0;
#endif
    return ::QB_IOCTLSOCKET(socket.native_handle(), FIONREAD, &held) == 0 ? static_cast<std::ptrdiff_t>(held) : -1;
}

/// Closes a silent peer once the case has read what it judges, or after a minute: a call that blocks on that peer
/// returns only then.
class LateClose {
    std::promise<void> _judged;
    std::thread        _thread;

public:
    explicit LateClose(Pair &pair)
        : _thread([&pair, judged = _judged.get_future()] {
            static_cast<void>(judged.wait_for(60s));
            pair.peer.close();
        }) {}

    ~LateClose() {
        if (_thread.joinable())
            now();
    }

    void
    now() {
        _judged.set_value();
        _thread.join();
    }
};

/// What a peer that writes 64 KiB chunks as fast as the socket takes them, and never reads, met within `budget`.
struct Flood {
    std::size_t accepted     = 0;
    bool        write_failed = false;
    int         error        = 0;
    double      failed_ms    = -1;
};

Flood
write_without_reading(qb::io::tcp::socket &peer, std::chrono::milliseconds budget) {
    peer.set_nonblocking(true);
    Flood                   out;
    const auto              start = steady::now();
    const std::vector<char> chunk(64 * 1024, 'w');
    while (steady::now() - start < budget) {
        qb::io::async::run(EVRUN_NOWAIT);
        const int n = peer.write(chunk.data(), chunk.size());
        if (n > 0) {
            out.accepted += static_cast<std::size_t>(n);
            continue;
        }
        const int error = qb::io::socket::get_last_errno();
        if (n < 0 && !qb::io::socket::not_send_error(error)) {
            out.write_failed = true;
            out.error        = error;
            out.failed_ms    = ms_since(start);
            break;
        }
        std::this_thread::sleep_for(1ms); // the socket is full: the loop must read before it takes more
    }
    return out;
}

/// A standalone object on `input<>` alone over a plain TCP socket: it reads and drops.
class PlainInput : public qb::io::async::input<PlainInput> {
    qb::io::tcp::socket       _transport;
    qb::allocator::pipe<char> _in;

public:
    using Protocol = qb::protocol::text::command<PlainInput>;

    std::size_t disconnected_events = 0;

    qb::io::tcp::socket &
    transport() noexcept {
        return _transport;
    }
    qb::allocator::pipe<char> &
    in() noexcept {
        return _in;
    }
    [[nodiscard]] std::size_t
    pendingRead() const noexcept {
        return _in.size();
    }
    int
    read() noexcept {
        constexpr std::size_t chunk = 4096;
        auto *const           into  = _in.allocate_back(chunk);
        const int             ret   = _transport.read(into, chunk);
        _in.free_back(ret > 0 ? chunk - static_cast<std::size_t>(ret) : chunk);
        return ret;
    }
    void
    flush(std::size_t size) noexcept {
        _in.free_front(size);
    }
    void
    eof() noexcept {
        if (_in.empty())
            _in.reset();
        else
            _in.reorder();
    }
    void
    on(Protocol::message &&) {}
    void
    on(qb::io::async::event::disconnected &&) noexcept {
        ++disconnected_events;
    }
};

/// A standalone object on `output<>` alone over a plain TCP socket: it writes what it is given.
class PlainOutput : public qb::io::async::output<PlainOutput> {
    qb::io::tcp::socket       _transport;
    qb::allocator::pipe<char> _out;

public:
    std::size_t disconnected_events = 0;

    qb::io::tcp::socket &
    transport() noexcept {
        return _transport;
    }
    qb::allocator::pipe<char> &
    out() noexcept {
        return _out;
    }
    [[nodiscard]] std::size_t
    pendingWrite() const noexcept {
        return _out.size();
    }
    [[nodiscard]] std::size_t
    max_write_buffer_size() const noexcept {
        return static_cast<std::size_t>(-1);
    }
    int
    write() noexcept {
        if (_out.empty())
            return 0;
        const int ret = _transport.write(_out.begin(), _out.size());
        if (ret > 0)
            _out.free_front(static_cast<std::size_t>(ret));
        return ret;
    }
    void
    on(qb::io::async::event::disconnected &&) noexcept {
        ++disconnected_events;
    }
};

/// A client connected over a unix-domain stream socket to `peer`, its watcher started.
void
connect_unix(Client &client, qb::io::tcp::listener &listener, qb::io::tcp::socket &peer, qb::io::test::unix_socket_path const &path) {
    ASSERT_EQ(listener.listen_un(path.path), qb::io::SocketStatus::Done);
    ASSERT_EQ(client.transport().connect_un(path.path), qb::io::SocketStatus::Done);
    ASSERT_EQ(listener.accept(peer), qb::io::SocketStatus::Done);
    client.start();
}

class CloseAfterPeer : public CleanLoop {};

/// A timer's firings: what the loop passes a pump ran did (the pump's case).
struct Fired {
    int times = 0;

    void
    on_timer(ev::timer &, int) {
        ++times;
    }
};

} // namespace close_after_peer_test

using namespace close_after_peer_test;
using qb::io::test::unix_socket_path;

// The fixtures' pump() is a window -- "let it happen", or "what must not happen did not" --, and a window in which no
// loop pass ran proves nothing either way: a host that stalled past it before its first look at the clock ran none
// (Huly QB-1283). A pump of no time at all is that host: a timer due at once is
// fired by its one pass (the loop's iteration count cannot tell: qb's run() makes no libev pass with nothing due).
TEST_F(CloseAfterPeer, APumpOfNoTimeRunsOneLoopPass) {
    Fired     fired;
    ev::timer due(qb::io::async::listener::current.loop());
    due.set<Fired, &Fired::on_timer>(&fired);
    due.start(0., 0.);
    pump(0ms);
    due.stop();
    EXPECT_EQ(fired.times, 1) << "the pump ran no loop pass";
}

// The defect, as a peer meets it: after our disconnect() it goes on writing and never reads. In 3.3 it filled the two
// socket buffers (2.7 MB on Linux, 327 KB on Windows) and then blocked for ever: no write failed.
TEST_F(CloseAfterPeer, APeerThatKeepsWritingSeesItsWritesFailAndNeverBlocksForEver) {
    Client client;
    Pair   pair;
    ASSERT_NO_FATAL_FAILURE(connect_pair(client, pair));
    const auto handle = client.transport().native_handle();
    const auto bound  = std::chrono::duration_cast<std::chrono::milliseconds>(client.linger());
    ASSERT_EQ(bound, 2000ms) << "the default bound of a close after the peer";

    client.disconnect();
    ASSERT_TRUE(pump_until_disposed(client));
    EXPECT_FALSE(client.transport().is_open()) << "the transport must be closed for the object once it ended the connection";

    const Flood flood = write_without_reading(pair.peer, kHangBound);
    EXPECT_TRUE(flood.write_failed) << "a peer that keeps writing must see its writes fail: it had " << flood.accepted
                                    << " octets accepted and was then left blocked";
    ASSERT_TRUE(pump_while_not([&] { return !descriptor_open(handle); })) << "the descriptor was never closed";
    EXPECT_EQ(closing(), 0u);
}

// What cuts that peer is the byte budget, not the bound: with a bound of 60 s only the budget can end the close inside
// the window. Without it the loop read 19 GB in 2 s on Linux for one such peer.
TEST_F(CloseAfterPeer, TheByteBudgetCutsAPeerThatNeverStopsWriting) {
    const std::size_t budget = qb::io::async::detail::closing_socket_byte_budget();
    Client            client;
    Pair              pair;
    ASSERT_NO_FATAL_FAILURE(connect_pair(client, pair));
    client.set_linger(60s);
    client.disconnect();
    ASSERT_TRUE(pump_until_disposed(client));
    ASSERT_EQ(closing(), 1u) << "the peer is still open: one socket is closing after it";

    const Flood flood = write_without_reading(pair.peer, kHangBound);
    EXPECT_TRUE(flood.write_failed) << "a peer that never stops writing was read for the whole bound: " << flood.accepted
                                    << " octets accepted in 30 s";
    EXPECT_GE(flood.accepted, budget) << "the peer was cut before the budget";
    EXPECT_LE(flood.accepted, budget + (std::size_t{16} << 20)) << "far more than the budget and the socket buffers was taken";
    EXPECT_TRUE(pump_while_not([] { return closing() == 0u; }));
}

// What the budget must NOT cut: a peer that had a full pipe on its way when it reads our EOF. It writes, with no loop
// pass of ours, until the two socket buffers take nothing more, and stops; the loop then reads all of it, the peer
// reads our last bytes and a clean EOF, and the close ends when the peer closes. A budget under what the buffers hold
// (measured: 1 MiB) resets that peer.
TEST_F(CloseAfterPeer, APeerThatFillsThePipeAndStopsIsReadToItsEnd) {
    Client client;
    Pair   pair;
    ASSERT_NO_FATAL_FAILURE(connect_pair(client, pair));
    const auto handle = client.transport().native_handle();
    client.publish(LAST);
    ASSERT_TRUE(pump_while_not([&] { return client.out().size() == 0u; }));
    client.set_linger(20s);
    client.disconnect();
    ASSERT_TRUE(pump_until_disposed(client));

    pair.peer.set_nonblocking(true);
    const std::vector<char> chunk(64 * 1024, 'p');
    const std::size_t       budget  = qb::io::async::detail::closing_socket_byte_budget();
    std::size_t             stuffed = 0;
    int                     blocked = 0;
    bool                    failed  = false;
    // No loop pass: nothing reads. Half the budget at most, on a host whose socket buffers would hold more than it.
    while (blocked < 50 && stuffed < budget / 2) {
        const int n = pair.peer.write(chunk.data(), chunk.size());
        if (n > 0) {
            stuffed += static_cast<std::size_t>(n);
            blocked = 0;
        } else if (n < 0 && !qb::io::socket::not_send_error(qb::io::socket::get_last_errno())) {
            failed = true;
            break;
        } else {
            ++blocked;
            std::this_thread::sleep_for(1ms);
        }
    }
    ASSERT_FALSE(failed) << "the peer's writes failed before any loop pass";
    ASSERT_GT(stuffed, 4096u) << "the pipe took nothing";
    // The loop reads what the pipe held, until twenty passes in a row have found nothing: a cut would have reset the
    // connection by then.
    pump(300ms);
    ASSERT_TRUE(pump_while_not([] { return events_in(20) == 0u; })) << "the loop never came to the end of what the pipe held";
    EXPECT_TRUE(descriptor_open(handle)) << "the budget cut a peer that had only filled the socket buffers (" << stuffed << " octets)";
    EXPECT_EQ(closing(), 1u);
    const Read got = read_all(pair.peer);
    EXPECT_EQ(got.received, LAST);
    EXPECT_EQ(got.end, "EOF") << "a peer that stops when it reads EOF must end without a reset (error " << got.error << ")";
    pair.peer.close();
    EXPECT_TRUE(pump_while_not([&] { return !descriptor_open(handle); })) << "the peer closed: the descriptor must close";
    EXPECT_EQ(closing(), 0u);
}

// A STANDALONE object's close_after_deliver() ends in dispose(), like its disconnect(): no server keeps it for a linger
// on the io itself, so once its output is delivered its descriptor goes to the loop and the close takes the closer's
// byte budget. (A server SESSION's close_after_deliver() lingers on the io, bounded in time alone: the upload it
// answers early may be larger than any budget -- session-close-after-peer.cpp.) Against a peer that never stops
// writing, the object's close is cut at the budget, not at its linger() of 60 s; against a peer that had bytes on
// their way and stops when it reads our EOF, the peer reads our last bytes, then EOF -- no reset, which on Windows
// would have destroyed them -- and the close ends when the peer closes.
TEST_F(CloseAfterPeer, AStandaloneObjectsCloseAfterDeliverIsCutAtTheByteBudgetNotAtItsLinger) {
    const std::size_t budget = qb::io::async::detail::closing_socket_byte_budget();
    {
        SCOPED_TRACE("a peer that never stops writing");
        Client client;
        Pair   pair;
        ASSERT_NO_FATAL_FAILURE(connect_pair(client, pair));
        client.set_linger(60s);
        client.publish(LAST);
        client.close_after_deliver();
        ASSERT_TRUE(pump_until_disposed(client)) << "a standalone object's close_after_deliver() did not dispose once its output was delivered";
        EXPECT_FALSE(client.transport().is_open()) << "the object kept the descriptor: it lingers on the io itself, as a session does";
        ASSERT_EQ(closing(), 1u) << "the peer is still open: one socket is closing after it";

        const Flood flood = write_without_reading(pair.peer, kHangBound);
        EXPECT_TRUE(flood.write_failed) << "a peer that never stops writing was read past the budget, towards linger(): " << flood.accepted
                                        << " octets accepted in 30 s";
        EXPECT_GE(flood.accepted, budget) << "the peer was cut before the budget";
        EXPECT_LE(flood.accepted, budget + (std::size_t{16} << 20)) << "far more than the budget and the socket buffers was taken";
        EXPECT_TRUE(pump_while_not([] { return closing() == 0u; }));
    }
    {
        SCOPED_TRACE("a peer that stops when it reads our EOF");
        Client client;
        Pair   pair;
        ASSERT_NO_FATAL_FAILURE(connect_pair(client, pair));
        client.set_linger(20s);
        client.publish(LAST);
        client.close_after_deliver();
        ASSERT_TRUE(pump_until_disposed(client));
        // The peer has bytes on their way when it meets our close: written with no loop pass of ours, far under the
        // budget. A close with them unread would be a reset, and on Windows the peer would lose our last bytes.
        pair.peer.set_nonblocking(true);
        const std::vector<char> chunk(64 * 1024, 'p');
        std::size_t             sent = 0;
        for (int blocked = 0; blocked < 50 && sent < (std::size_t{1} << 20);) {
            const int n = pair.peer.write(chunk.data(), chunk.size());
            if (n > 0) {
                sent += static_cast<std::size_t>(n);
                blocked = 0;
            } else {
                ASSERT_TRUE(n == 0 || qb::io::socket::not_send_error(qb::io::socket::get_last_errno()))
                    << "the peer's writes failed before any loop pass";
                ++blocked;
                std::this_thread::sleep_for(1ms);
            }
        }
        ASSERT_GT(sent, 4096u) << "the pipe took nothing";
        const Read got = read_all(pair.peer); // pumps the loop: it reads and drops what the peer sent
        EXPECT_EQ(got.received, LAST) << "the peer did not read the object's last bytes (it had sent " << sent << " octets)";
        EXPECT_EQ(got.end, "EOF") << "the peer did not read a clean end after them";
        EXPECT_EQ(closing(), 1u) << "the peer has not closed: the loop still holds the descriptor, within linger()";
        pair.peer.close();
        EXPECT_TRUE(pump_while_not([] { return closing() == 0u; })) << "the peer closed: the close must end at once, not at linger()";
    }
}

// The common case: the peer closes when it reads our EOF. Nothing may wait for the bound.
TEST_F(CloseAfterPeer, APeerThatClosesOnOurEofEndsTheCloseAtOnce) {
    Client client;
    Pair   pair;
    ASSERT_NO_FATAL_FAILURE(connect_pair(client, pair));
    const auto handle = client.transport().native_handle();
    client.set_linger(20s); // only the peer's close can end it inside the test

    client.publish(LAST);
    ASSERT_TRUE(pump_while_not([&] { return client.out().size() == 0u; }));
    client.disconnect();
    ASSERT_TRUE(pump_until_disposed(client));
    const Read got = read_all(pair.peer);
    EXPECT_EQ(got.received, LAST);
    EXPECT_EQ(got.end, "EOF");
    EXPECT_EQ(closing(), 1u) << "the peer has not closed yet: the loop holds the descriptor";
    EXPECT_TRUE(descriptor_open(handle));
    pair.peer.close();
    EXPECT_TRUE(pump_while_not([&] { return !descriptor_open(handle); })) << "the peer closed: our descriptor must close at once";
    EXPECT_EQ(closing(), 0u);
}

// The GOAWAY case: the peer's own bytes are unread when we end, it writes again, and only then reads. A close at once,
// or after a read of what is there, loses our last bytes on Windows (a reset).
TEST_F(CloseAfterPeer, OurLastBytesReachAPeerWhoseInputWasLeftUnread) {
    Client client;
    Pair   pair;
    ASSERT_NO_FATAL_FAILURE(connect_pair(client, pair));
    const auto handle = client.transport().native_handle();
    client.set_linger(20s);

    client.publish(LAST);
    ASSERT_TRUE(pump_while_not([&] { return client.out().size() == 0u; }));
    const std::vector<char> unread(4096, 'u');
    ASSERT_EQ(pair.peer.write(unread.data(), unread.size()), 4096); // no loop pass reads it: the disconnect is handled first
    client.disconnect();
    ASSERT_TRUE(pump_until_disposed(client));
    pump(300ms); // a reset, if the close sent one, has reached the peer
    EXPECT_EQ(pair.peer.write("again", 5), 5);
    pump(300ms); // and the reset its own write may have drawn
    const Read got = read_all(pair.peer);
    EXPECT_EQ(got.received, LAST) << "our last bytes were lost";
    EXPECT_EQ(got.end, "EOF") << "then a clean EOF, not a reset (error " << got.error << ")";
    pair.peer.close();
    EXPECT_TRUE(pump_while_not([&] { return !descriptor_open(handle); })) << "nothing may be left once the peer closed";
}

// The object destroyed right after its dispose, the close still under way: in 3.3 its destructor closed the half-closed
// socket with input unread, and a Windows peer lost our last bytes.
TEST_F(CloseAfterPeer, TheObjectDestroyedDuringTheCloseLosesNothing) {
    auto client = std::make_unique<Client>();
    Pair pair;
    ASSERT_NO_FATAL_FAILURE(connect_pair(*client, pair));
    const auto handle = client->transport().native_handle();
    client->set_linger(20s);

    client->publish(LAST);
    ASSERT_TRUE(pump_while_not([&] { return client->out().size() == 0u; }));
    const std::vector<char> unread(4096, 'u');
    ASSERT_EQ(pair.peer.write(unread.data(), unread.size()), 4096);
    client->disconnect();
    ASSERT_TRUE(pump_until_disposed(*client));
    client.reset(); // gone
    EXPECT_TRUE(descriptor_open(handle)) << "the descriptor must outlive the object: the loop is closing it after the peer";
    pump(300ms);
    EXPECT_EQ(pair.peer.write("again", 5), 5);
    pump(300ms);
    const Read got = read_all(pair.peer);
    EXPECT_EQ(got.received, LAST) << "our last bytes were lost";
    EXPECT_EQ(got.end, "EOF") << "(error " << got.error << ")";
    pair.peer.close();
    EXPECT_TRUE(pump_while_not([&] { return !descriptor_open(handle); }));
}

// The object reconnected right after its dispose -- the shape of the HTTP/2 client, of qbm-redis and qbm-pgsql. The old
// peer still gets our last bytes and a clean EOF, the new connection works and never waits.
TEST_F(CloseAfterPeer, TheObjectReconnectedDuringTheCloseLosesNothingAndDoesNotWait) {
    Client client;
    Pair   old_pair;
    ASSERT_NO_FATAL_FAILURE(connect_pair(client, old_pair));
    const auto old_handle = client.transport().native_handle();
    client.set_linger(20s);

    client.publish(LAST);
    ASSERT_TRUE(pump_while_not([&] { return client.out().size() == 0u; }));
    const std::vector<char> unread(4096, 'u');
    ASSERT_EQ(old_pair.peer.write(unread.data(), unread.size()), 4096);
    client.disconnect();
    ASSERT_TRUE(pump_until_disposed(client));

    Pair new_pair;
    ASSERT_NO_FATAL_FAILURE(listen_on(new_pair));
    qb::io::tcp::socket next;
    ASSERT_EQ(next.connect_v4("127.0.0.1", new_pair.port), qb::io::SocketStatus::Done);
    ASSERT_EQ(new_pair.listener.accept(new_pair.peer), qb::io::SocketStatus::Done);
    const auto start = steady::now();
    client.reconnect_over(std::move(next));
    const double reconnect_ms = ms_since(start);
    const auto   new_handle   = client.transport().native_handle();
    ASSERT_NE(new_handle, old_handle) << "the old descriptor is still open in the loop: the new connection has another";
    client.publish(std::string_view{"next"});
    pump(300ms);
    EXPECT_EQ(old_pair.peer.write("again", 5), 5);
    pump(300ms);
    const Read old_got = read_all(old_pair.peer);
    const Read new_got = read_all(new_pair.peer, 200ms);
    ASSERT_EQ(new_pair.peer.write("pong\n", 5), 5);
    ASSERT_TRUE(pump_while_not([&] { return client.messages == 1u; })) << "the new connection reads nothing";
    EXPECT_EQ(old_got.received, LAST) << "the old connection's last bytes were lost to the reconnection";
    EXPECT_EQ(old_got.end, "EOF") << "(error " << old_got.error << ")";
    EXPECT_EQ(new_got.received, "next");
    EXPECT_TRUE(client.is_connected());
    EXPECT_EQ(client.dispose_events, 1u) << "the old connection's close must not dispose the new one";
    EXPECT_LT(reconnect_ms, 10000.) << "a reconnection must not wait for the old connection's close";
    old_pair.peer.close();
    EXPECT_TRUE(pump_while_not([&] { return !descriptor_open(old_handle); }));
    EXPECT_TRUE(client.is_connected()) << "the old descriptor's close ended the new connection";
}

// Against a peer that neither closes nor writes, on(event::dispose&&) runs when it ran -- in the pass that tears the
// connection down, with on(event::disconnected&&) -- and the loop closes the descriptor at the bound.
TEST_F(CloseAfterPeer, TheHooksKeepTheirTimingAndTheBoundClosesTheDescriptorOfASilentPeer) {
    Client client;
    Pair   pair;
    ASSERT_NO_FATAL_FAILURE(connect_pair(client, pair));
    const auto handle = client.transport().native_handle();
    client.set_linger(400ms);
    const auto asked = steady::now(); // before the bound is armed: the floor below is the bound itself
    client.disconnect();
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
    EXPECT_EQ(client.dispose_events, 1u) << "on(event::dispose&&) must run in the dispose() that ran on(event::disconnected&&)";
    EXPECT_TRUE(client.descriptor_open_in_dispose) << "the descriptor is the loop's now, and still open: the peer has not closed";
    EXPECT_EQ(client.closing_in_dispose, 1u);
    ASSERT_TRUE(pump_while_not([&] { return !descriptor_open(handle); })) << "the bound never closed the descriptor";
    const double closed_ms = ms_since(asked);
    EXPECT_GE(closed_ms, 400.) << "the descriptor closed before the bound although the peer neither closed nor failed";
    EXPECT_EQ(closing(), 0u);
    EXPECT_EQ(read_all(pair.peer).end, "EOF");
}

// What the two hooks see of the transport. on(event::disconnected&&) is unchanged: the transport as the connection left
// it. on(event::dispose&&) after an own-ended connection now sees what it always saw after a peer-ended one: a closed
// transport, no handle, no peer -- read the peer in on(event::disconnected&&).
TEST_F(CloseAfterPeer, TheDisposeHookSeesAClosedTransportWhoeverEndedTheConnection) {
    {
        SCOPED_TRACE("ended by this object");
        Client client;
        Pair   pair;
        ASSERT_NO_FATAL_FAILURE(connect_pair(client, pair));
        client.disconnect();
        ASSERT_TRUE(pump_until_disposed(client));
        EXPECT_TRUE(client.open_in_disconnected);
        EXPECT_EQ(client.peer_port_at_disconnect, pair.port);
        EXPECT_FALSE(client.transport_open_in_dispose);
        EXPECT_EQ(client.peer_port_in_dispose, 0u);
        EXPECT_FALSE(client.transport().is_open());
        EXPECT_EQ(client.transport().native_handle(), qb::io::invalid_socket);
        pair.peer.close();
        ASSERT_TRUE(pump_while_not([] { return closing() == 0u; })); // nothing of this connection is left for the next
    }
    {
        SCOPED_TRACE("ended by the peer");
        Client client;
        Pair   pair;
        ASSERT_NO_FATAL_FAILURE(connect_pair(client, pair));
        pair.peer.close();
        ASSERT_TRUE(pump_until_disposed(client));
        EXPECT_TRUE(client.open_in_disconnected);
        EXPECT_EQ(client.peer_port_at_disconnect, pair.port);
        EXPECT_FALSE(client.transport_open_in_dispose);
        EXPECT_EQ(client.peer_port_in_dispose, 0u);
        EXPECT_FALSE(client.descriptor_open_in_dispose) << "a peer-ended connection is closed outright, as before";
        EXPECT_EQ(client.closing_in_dispose, 0u);
    }
}

// The loop goes first -- listener::clear(), a thread ending -- with a close still pending: the descriptor goes with it.
TEST_F(CloseAfterPeer, ClearingTheLoopClosesWhatItWasClosing) {
    Client client;
    Pair   pair;
    ASSERT_NO_FATAL_FAILURE(connect_pair(client, pair));
    const auto handle = client.transport().native_handle();
    client.set_linger(20s);
    client.disconnect();
    ASSERT_TRUE(pump_until_disposed(client));
    ASSERT_EQ(closing(), 1u);
    ASSERT_TRUE(descriptor_open(handle));
    qb::io::async::listener::current.clear();
    EXPECT_FALSE(descriptor_open(handle)) << "a descriptor nobody owns any more survived the loop";
    EXPECT_EQ(closing(), 0u);
    EXPECT_EQ(read_all(pair.peer, kHangBound, false).end, "EOF");
}

// The last read before the final close, and what it is for. The loop is cleared while the peer has read nothing: octets
// this side wrote are still in ITS OWN send queue, the FIN behind them, and the peer's late bytes sit unread. A close
// with input unread aborts the connection and drops that queue; a close after one last read goes on delivering. So the
// peer, when it finally reads, must get every octet the socket took, then a clean EOF.
TEST_F(CloseAfterPeer, TheLastReadBeforeTheFinalCloseKeepsWhatIsStillToBeDelivered) {
    Client client;
    Pair   pair;
    ASSERT_NO_FATAL_FAILURE(connect_pair(client, pair, 8192)); // what the socket takes past that waits on this side
    const auto handle = client.transport().native_handle();
    client.set_linger(20s);
    const std::string payload(64 * 1024, 'd');
    for (int i = 0; i < 4096 && client.out().size() < 4 * payload.size(); ++i) { // until the socket takes no more
        client.publish(std::string_view{payload});
        qb::io::async::run(EVRUN_NOWAIT);
        qb::io::async::run(EVRUN_NOWAIT);
    }
    pump(50ms);
    client.disconnect(); // what is still in the OBJECT is dropped with it, as before
    ASSERT_TRUE(pump_until_disposed(client));
    const std::size_t taken = client.bytes_written(); // what the socket took: all of it must arrive
    ASSERT_EQ(closing(), 1u);
    const std::vector<char> late(4096, 'l');
    ASSERT_EQ(pair.peer.write(late.data(), late.size()), 4096); // arrives; no loop pass reads it
    // ARRIVED, looked at without consuming anything and without a loop pass. 50 ms were given: octets that reach the
    // socket after its close draw a reset, and the peer reads that where it was to read what was still to be delivered.
    bool       arrived  = false;
    const auto deadline = steady::now() + kHangBound;
    while (!arrived && steady::now() < deadline) {
        char octet = 0;
        arrived    = static_cast<int>(::recv(handle, &octet, 1, MSG_PEEK)) == 1;
        if (!arrived)
            std::this_thread::sleep_for(1ms);
    }
    ASSERT_TRUE(arrived) << "the peer's late bytes never arrived";
    // How much a socket takes is the system's: what the case needs is that the peer has not received all of it.
    const std::ptrdiff_t received = readable_now(pair.peer);
    ASSERT_GT(received, 0);
    ASSERT_LT(static_cast<std::size_t>(received), taken) << "nothing waits on this side for the final close to drop";
    qb::io::async::listener::current.clear(); // the closing socket ends here, its input unread
    std::this_thread::sleep_for(100ms);
    const Read got = read_all(pair.peer, kHangBound, false);
    EXPECT_EQ(got.received.size(), taken) << "the final close dropped what was still to be delivered";
    EXPECT_EQ(got.end, "EOF") << "the socket was closed with input unread: a reset (error " << got.error << ")";
}

// The cap: at most closing_sockets_cap() sockets on a loop; one more closes the OLDEST at once. Without it a thread
// that ends connections faster than their peers close them holds close rate x bound descriptors (measured: a limit of
// 256, the 250th connect fails with EMFILE).
TEST_F(CloseAfterPeer, TheCapClosesTheOldestFirstAndTheCountNeverExceedsIt) {
    const std::size_t     cap = qb::io::async::detail::closing_sockets_cap();
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    const auto                       port = listener.local_endpoint().port();
    std::vector<qb::io::tcp::socket> peers(cap + 2);
    std::vector<::socket_type>       handles(cap + 2);
    std::size_t                      most = 0;
    for (std::size_t i = 0; i < cap + 2; ++i) {
        auto client = std::make_unique<Client>();
        ASSERT_EQ(client->transport().connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done) << "close " << i;
        ASSERT_EQ(listener.accept(peers[i]), qb::io::SocketStatus::Done);
        handles[i] = client->transport().native_handle();
        client->set_linger(60s); // the bound cannot interfere
        client->start();
        client->disconnect();
        ASSERT_TRUE(pump_until_disposed(*client));
        client.reset();
        most = std::max(most, closing());
        // No socket is created between the dispose and these reads: a closed number has not been handed out again.
        if (i + 1 == cap) {
            EXPECT_EQ(closing(), cap);
            EXPECT_TRUE(descriptor_open(handles[0])) << "the cap closed a socket before it was reached";
        }
        if (i >= cap) {
            const std::size_t evicted = i - cap; // the oldest still closing before this close
            EXPECT_FALSE(descriptor_open(handles[evicted])) << "close " << i << " did not close the oldest closing socket";
            EXPECT_TRUE(descriptor_open(handles[evicted + 1])) << "close " << i << " closed a socket that was not the oldest";
            EXPECT_EQ(closing(), cap);
        }
    }
    EXPECT_EQ(most, cap) << "the count went above the cap";
    // From the peers' side: the evicted connection is closed -- a write to it draws a reset, and the writes made once
    // that has arrived fail: waited for, never given 50 ms --; another still drops what it gets: a write, the 50 ms a
    // reset would have come in, and a second write is taken.
    static_cast<void>(peers[0].write("x", 1));
    const auto refused = [&] {
        return peers[0].write("x", 1) == -1;
    };
    EXPECT_TRUE(pump_while_not(refused)) << "the evicted connection still takes writes";
    static_cast<void>(peers[cap + 1].write("x", 1));
    pump(50ms);
    EXPECT_EQ(peers[cap + 1].write("x", 1), 1) << "a connection under the cap was closed";
}

// set_linger(zero) closes IN the dispose pass, with no closing socket at any moment: read inside on(event::dispose&&)
// -- after the pump a socket that lived one pass is gone.
TEST_F(CloseAfterPeer, ALingerOfZeroClosesInTheDisposePass) {
    Client client;
    Pair   pair;
    ASSERT_NO_FATAL_FAILURE(connect_pair(client, pair));
    client.set_linger(qb::duration::zero());
    client.disconnect();
    ASSERT_TRUE(pump_until_disposed(client));
    EXPECT_FALSE(client.descriptor_open_in_dispose) << "a zero linger must close in the dispose pass";
    EXPECT_EQ(client.closing_in_dispose, 0u) << "a zero linger went through a closing socket";
    EXPECT_EQ(read_all(pair.peer).end, "EOF");
}

// A NEGATIVE linger is "at once" too, as set_linger() says ("zero or less"): a computed bound that went below zero
// must not be read as the internal "keep the descriptor" value, which left the half-closed descriptor in the object.
TEST_F(CloseAfterPeer, ANegativeLingerClosesInTheDisposePassLikeZero) {
    Client client;
    Pair   pair;
    ASSERT_NO_FATAL_FAILURE(connect_pair(client, pair));
    client.set_linger(-1ms);
    client.disconnect();
    ASSERT_TRUE(pump_until_disposed(client));
    EXPECT_FALSE(client.transport_open_in_dispose) << "a negative linger kept the transport, half-closed, in the object";
    EXPECT_FALSE(client.descriptor_open_in_dispose) << "a negative linger must close in the dispose pass";
    EXPECT_EQ(client.closing_in_dispose, 0u);
    EXPECT_EQ(read_all(pair.peer).end, "EOF");
}

// A peer that had ALREADY closed when this object ends the connection costs no closing socket: what is readable is
// read in the call, the EOF is found there, and the descriptor is closed in the dispose pass.
TEST_F(CloseAfterPeer, APeerThatHadAlreadyClosedCostsNoClosingSocket) {
    Client client;
    Pair   pair;
    ASSERT_NO_FATAL_FAILURE(connect_pair(client, pair));
    const auto handle = client.transport().native_handle();
    client.set_linger(20s);
    pair.peer.close();
    // Its FIN has ARRIVED before this object ends the connection (a loopback may deliver it after close() returns):
    // the socket reads EOF, looked at without consuming anything and without a loop pass.
    bool       eof_arrived = false;
    const auto deadline    = steady::now() + kHangBound;
    while (!eof_arrived && steady::now() < deadline) {
        char      octet = 0;
        const int n     = static_cast<int>(::recv(handle, &octet, 1, MSG_PEEK));
        eof_arrived     = n == 0;
        if (!eof_arrived)
            std::this_thread::sleep_for(1ms);
    }
    ASSERT_TRUE(eof_arrived) << "the peer's FIN never arrived";
    client.disconnect(); // ...and this object ends the connection itself
    ASSERT_TRUE(pump_until_disposed(client));
    EXPECT_NE(client.reason, 0) << "the connection was ended by the peer's EOF, not by this object: the case proves nothing";
    EXPECT_FALSE(client.descriptor_open_in_dispose) << "the peer had closed: nothing to wait for";
    EXPECT_EQ(client.closing_in_dispose, 0u) << "a closing socket was made for a peer that had already closed";
}

// A transport that was never started is still in blocking mode (a blocking connect, then a teardown that completes in
// the call: the modules' disconnect_now()). The loop takes its descriptor without blocking on it: against a peer that
// says nothing the call returns at once, where a read of a blocking socket would wait for the peer.
TEST_F(CloseAfterPeer, ATransportNeverStartedIsTakenByTheLoopWithoutBlocking) {
    Client client;
    Pair   pair;
    ASSERT_NO_FATAL_FAILURE(listen_on(pair));
    ASSERT_EQ(client.transport().connect_v4("127.0.0.1", pair.port), qb::io::SocketStatus::Done);
    ASSERT_EQ(pair.listener.accept(pair.peer), qb::io::SocketStatus::Done);
    const auto handle = client.transport().native_handle();
    client.set_linger(60s);
    // The peer stays silent until the checks are made: a teardown that blocked on a read returns only at its close.
    LateClose  late_close{pair};
    const auto start = steady::now();
    client.drop_now(); // never start()ed: the teardown completes in the call
    const double returned_ms = ms_since(start);
    const bool   disposed    = client.dispose_events == 1u;
    const bool   on_the_loop = closing() == 1u && descriptor_open(handle);
    const int    mode        = qb::io::socket::test_nonblocking(handle); // -1 on Windows: a raw descriptor's is unknown
    late_close.now();
    EXPECT_TRUE(disposed);
    EXPECT_LT(returned_ms, 30000.) << "the teardown waited for the peer: the descriptor was read in blocking mode";
    EXPECT_TRUE(on_the_loop) << "the silent peer's connection was not given to the loop";
#if !defined(_WIN32)
    // The object cannot know the mode of a transport it never started: the closer sets it (Huly QB-1284).
    EXPECT_EQ(mode, 1) << "the loop holds a descriptor the object never made non-blocking, and nothing set it";
#else
    static_cast<void>(mode);
#endif
    EXPECT_TRUE(pump_while_not([&] { return !descriptor_open(handle); })) << "the peer closed: the descriptor must close";
}

// An object that STARTED made its descriptor non-blocking there, and knows it: its close sets the mode no second time
// (Huly QB-1284: two fcntl() a connection, counted against 3.3.0). Counted by
// the mode itself: the application made the socket blocking again after the start -- what the object cannot know --,
// so the descriptor the loop holds is still blocking if no call was made, non-blocking if one was. And the loop's
// closer reads it without blocking (MSG_DONTWAIT) against a peer that never ends: only a thread's close, a minute later,
// would release a read that waited.
TEST_F(CloseAfterPeer, AStartedObjectsCloseSetsNoModeAgainAndAPeerThatNeverEndsHoldsNothing) {
#if defined(_WIN32)
    GTEST_SKIP() << "Winsock cannot read a descriptor's mode, and its closer sets it: its reads take no MSG_DONTWAIT";
#else
    Client client;
    Pair   pair;
    ASSERT_NO_FATAL_FAILURE(connect_pair(client, pair));
    const auto handle = client.transport().native_handle();
    ASSERT_EQ(qb::io::socket::test_nonblocking(handle), 1) << "the start made it non-blocking";
    ASSERT_EQ(client.transport().set_nonblocking(false), 0); // the application's, after the start
    client.set_linger(60s);
    LateClose  late_close{pair};
    const auto start = steady::now();
    client.disconnect();
    const bool   disposed    = pump_while_not([&] { return client.dispose_events == 1u; });
    const double disposed_ms = ms_since(start);
    pump(100ms); // the closer's reads of a peer that says nothing
    const double held_ms     = ms_since(start);
    const bool   on_the_loop = closing() == 1u && descriptor_open(handle);
    const int    mode        = qb::io::socket::test_nonblocking(handle);
    late_close.now();
    EXPECT_TRUE(disposed);
    EXPECT_LT(disposed_ms, 30000.) << "a pass waited for the peer: the closer read a blocking descriptor";
    EXPECT_LT(held_ms, 30000.) << "a pass waited for the peer: the closer read a blocking descriptor";
    EXPECT_TRUE(on_the_loop) << "the silent peer's connection was not given to the loop";
    EXPECT_EQ(mode, 0) << "the close set the mode of a descriptor its object made non-blocking at its start";
    EXPECT_TRUE(pump_while_not([&] { return !descriptor_open(handle); })) << "the peer closed: the descriptor must close";
#endif
}

// The same for the two other bases: an `input<>` and an `output<>` that started know it, and their end sets no mode
// (Huly QB-1284). Their bound is the default linger; the descriptor the loop holds is read for its mode.
template <typename Object>
void
expect_a_started_end_sets_no_mode() {
    Object object;
    Pair   pair;
    ASSERT_NO_FATAL_FAILURE(listen_on(pair));
    ASSERT_EQ(object.transport().connect_v4("127.0.0.1", pair.port), qb::io::SocketStatus::Done);
    ASSERT_EQ(pair.listener.accept(pair.peer), qb::io::SocketStatus::Done);
    if constexpr (requires { typename Object::Protocol; })
        object.template switch_protocol<typename Object::Protocol>(object);
    object.start();
    const auto handle = object.transport().native_handle();
    ASSERT_EQ(qb::io::socket::test_nonblocking(handle), 1) << "the start made it non-blocking";
    ASSERT_EQ(object.transport().set_nonblocking(false), 0); // the application's, after the start
    // The peer never ends; were the closer's read to block, only this thread's close, a minute later, would release it.
    LateClose  late_close{pair};
    const auto start = steady::now();
    object.disconnect();
    const bool ended = pump_while_not([&] { return object.disconnected_events == 1u; });
    pump(100ms);
    const double held_ms = ms_since(start);
    const bool   on_loop = closing() == 1u;
    const int    mode    = qb::io::socket::test_nonblocking(handle);
    late_close.now();
    EXPECT_TRUE(ended);
    EXPECT_LT(held_ms, 30000.) << "a pass waited for the peer: the closer read a blocking descriptor";
    EXPECT_TRUE(on_loop) << "the silent peer's connection was not given to the loop";
    EXPECT_EQ(mode, 0) << "the end set the mode of a descriptor its object made non-blocking at its start";
    EXPECT_TRUE(pump_while_not([&] { return !descriptor_open(handle); })) << "the peer closed: the descriptor must close";
}

TEST_F(CloseAfterPeer, AStartedInputsEndSetsNoModeAgain) {
#if defined(_WIN32)
    GTEST_SKIP() << "Winsock cannot read a descriptor's mode, and its closer sets it: its reads take no MSG_DONTWAIT";
#else
    expect_a_started_end_sets_no_mode<PlainInput>();
#endif
}

TEST_F(CloseAfterPeer, AStartedOutputsEndSetsNoModeAgain) {
#if defined(_WIN32)
    GTEST_SKIP() << "Winsock cannot read a descriptor's mode, and its closer sets it: its reads take no MSG_DONTWAIT";
#else
    expect_a_started_end_sets_no_mode<PlainOutput>();
#endif
}

// A connection the io's own message-size guard ends is closed at once: nothing was said that a reset could destroy, the
// peer is the one that sent too much, and reading it for the bound would serve the flood.
TEST_F(CloseAfterPeer, AClientItsMessageSizeGuardEndsIsClosedAtOnce) {
    Client client;
    Pair   pair;
    ASSERT_NO_FATAL_FAILURE(connect_pair(client, pair));
    client.set_max_message_size(8);
    const std::string flood = std::string(64, 'x') + "\n" + std::string(4096, 'y');
    ASSERT_EQ(pair.peer.write(flood.data(), flood.size()), static_cast<int>(flood.size()));
    ASSERT_TRUE(pump_until_disposed(client));
    EXPECT_EQ(client.reason, static_cast<int>(qb::io::async::event::disconnect_reason::message_too_large));
    EXPECT_FALSE(client.descriptor_open_in_dispose) << "a connection the size guard ended must be closed in the dispose pass";
    EXPECT_EQ(client.closing_in_dispose, 0u) << "a flooder was handed to the loop";
    EXPECT_NE(read_all(pair.peer).end, "open") << "the peer of a flood must see the connection end";
}

// The reason the buffer guards end a connection with, input left unread.
TEST_F(CloseAfterPeer, AClientEndedForABufferOverflowIsClosedAtOnce) {
    Client client;
    Pair   pair;
    ASSERT_NO_FATAL_FAILURE(connect_pair(client, pair));
    const std::string unread(4096, 'u');
    ASSERT_EQ(pair.peer.write(unread.data(), unread.size()), 4096);
    client.disconnect(static_cast<int>(qb::io::async::event::disconnect_reason::buffer_overflow));
    ASSERT_TRUE(pump_until_disposed(client));
    EXPECT_EQ(client.reason, static_cast<int>(qb::io::async::event::disconnect_reason::buffer_overflow));
    EXPECT_FALSE(client.descriptor_open_in_dispose) << "a connection a buffer guard ended must be closed in the dispose pass";
    EXPECT_EQ(client.closing_in_dispose, 0u) << "a flooder was handed to the loop";
}

// The write-buffer guard itself: the peer does not read, the client queues past its cap.
TEST_F(CloseAfterPeer, AClientItsWriteBufferGuardEndsIsClosedAtOnce) {
    Client client;
    Pair   pair;
    ASSERT_NO_FATAL_FAILURE(connect_pair(client, pair));
    client.set_max_write_buffer_size(64 * 1024);
    const std::string chunk(1024 * 1024, 'w');
    for (int i = 0; i < 256 && client.disconnected_events == 0u; ++i) {
        client.publish(std::string_view{chunk});
        qb::io::async::run(EVRUN_NOWAIT);
    }
    ASSERT_TRUE(pump_until_disposed(client));
    EXPECT_EQ(client.reason, static_cast<int>(qb::io::async::event::disconnect_reason::buffer_overflow));
    EXPECT_FALSE(client.descriptor_open_in_dispose) << "a connection the write-buffer guard ended must be closed in the dispose pass";
    EXPECT_EQ(client.closing_in_dispose, 0u) << "a peer that does not read was handed to the loop";
}

// An object destroyed while still connected -- no disconnect(), no dispose -- closes at once, as before: a destructor
// makes no closing socket.
TEST_F(CloseAfterPeer, AConnectedObjectDestroyedClosesAtOnce) {
    auto client = std::make_unique<Client>();
    Pair pair;
    ASSERT_NO_FATAL_FAILURE(connect_pair(*client, pair));
    const auto handle = client->transport().native_handle();
    client->publish(LAST);
    ASSERT_TRUE(pump_while_not([&] { return client->out().size() == 0u; }));
    client.reset();
    EXPECT_FALSE(descriptor_open(handle));
    EXPECT_EQ(closing(), 0u) << "a destructor created a closing socket";
    const Read got = read_all(pair.peer);
    EXPECT_EQ(got.received, LAST);
    EXPECT_EQ(got.end, "EOF");
}

// An acceptor that ends itself keeps its listening socket, and with it its port, as before: a listening socket has no
// sending side and is never handed to the loop.
TEST_F(CloseAfterPeer, AnAcceptorThatDisconnectsKeepsItsListeningSocket) {
    Acceptor acceptor;
    ASSERT_EQ(acceptor.transport().listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    const auto port   = acceptor.transport().local_endpoint().port();
    const auto handle = acceptor.transport().native_handle();
    acceptor.start();
    acceptor.disconnect();
    ASSERT_TRUE(pump_while_not([&] { return acceptor.disconnected_events == 1u; }));
    pump(10ms);
    EXPECT_TRUE(acceptor.transport().is_open()) << "the listening socket left the acceptor";
    EXPECT_TRUE(descriptor_open(handle));
    EXPECT_EQ(closing(), 0u);
    qb::io::tcp::listener second;
    EXPECT_NE(second.listen_v4(port, "127.0.0.1"), 0) << "the acceptor gave its port up at its disconnect()";
}

// A datagram object that ends itself keeps its socket, as before: there is no stream to end.
TEST_F(CloseAfterPeer, ADatagramObjectThatDisconnectsKeepsItsSocket) {
    Datagram datagram;
    ASSERT_TRUE(datagram.transport().init());
    ASSERT_EQ(datagram.transport().bind_v4(0, "127.0.0.1"), 0);
    const auto handle = datagram.transport().native_handle();
    datagram.start();
    datagram.disconnect();
    ASSERT_TRUE(pump_while_not([&] { return datagram.disconnected_events == 1u; }));
    pump(10ms);
    EXPECT_TRUE(datagram.transport().is_open()) << "the datagram socket left the object";
    EXPECT_TRUE(descriptor_open(handle));
    EXPECT_EQ(closing(), 0u);
}

// A hundred closes in a row leave nothing behind. The census is the fixture's, taken after the loop's first use:
// counted from before it, the first case of a process read one descriptor "leaked" -- the loop's own.
TEST_F(CloseAfterPeer, AHundredClosesLeaveNoDescriptorBehind) {
    for (int i = 0; i < 100; ++i) {
        Client client;
        Pair   pair;
        ASSERT_NO_FATAL_FAILURE(connect_pair(client, pair));
        client.publish(LAST);
        client.disconnect();
        ASSERT_TRUE(pump_until_disposed(client)) << "close " << i;
        ASSERT_EQ(read_all(pair.peer).end, "EOF") << "close " << i;
        pair.peer.close();
        ASSERT_TRUE(pump_while_not([] { return closing() == 0u; })) << "close " << i;
    }
    expect_no_descriptor_left(census, "a descriptor leaked over a hundred closes");
}

// The peer closes when it reads our EOF: the loop closes at once, not at the bound.
TEST_F(CloseAfterPeer, AnAfUnixPeerThatClosesOnOurEofEndsTheClose) {
    const unix_socket_path path("close-after-peer-closes");
    qb::io::tcp::listener  listener;
    qb::io::tcp::socket    peer;
    Client                 client;
    client.set_linger(60s); // only the peer's close can end it inside the test
    ASSERT_NO_FATAL_FAILURE(connect_unix(client, listener, peer, path));
    const auto handle = client.transport().native_handle();

    client.publish(LAST);
    ASSERT_TRUE(pump_while_not([&] { return client.out().size() == 0u; })) << "our last bytes never left";
    client.disconnect();
    ASSERT_TRUE(pump_while_not([&] { return client.dispose_events == 1u; })) << "the teardown never ran";
    const Read got = read_all(peer);
    EXPECT_EQ(got.received, LAST);
    EXPECT_EQ(got.end, "EOF") << "error " << got.error;

    peer.close();
    EXPECT_TRUE(pump_while_not([&] { return !descriptor_open(handle); }))
        << "the peer closed: the descriptor must close at once, not at the bound or never";
    EXPECT_EQ(closing(), 0u);
}

// The peer's bytes are unread when we end, it writes again after our EOF, and only then reads: our last bytes, then EOF
// -- what it wrote is read and dropped, nothing is reset. The descriptor closes when the peer closes.
TEST_F(CloseAfterPeer, AnAfUnixPeerWhoseBytesWeLeftUnreadReadsOurLastBytesThenEof) {
    const unix_socket_path path("close-after-peer-unread");
    qb::io::tcp::listener  listener;
    qb::io::tcp::socket    peer;
    Client                 client;
    ASSERT_NO_FATAL_FAILURE(connect_unix(client, listener, peer, path));
    const auto handle = client.transport().native_handle();

    client.publish(LAST);
    ASSERT_TRUE(pump_while_not([&] { return client.out().size() == 0u; })) << "our last bytes never left";
    const std::vector<char> unread(4096, 'u');
    ASSERT_EQ(peer.write(unread.data(), unread.size()), 4096); // no loop pass reads it: the disconnect is handled first
    client.disconnect();
    ASSERT_TRUE(pump_while_not([&] { return client.dispose_events == 1u; })) << "the teardown never ran";
    pump(100ms);
    EXPECT_EQ(peer.write("again", 5), 5) << "the peer's write after our EOF failed";
    pump(100ms);
    const Read got = read_all(peer);
    EXPECT_EQ(got.received, LAST) << "our last bytes were lost";
    EXPECT_EQ(got.end, "EOF") << "then a clean EOF, not a reset (error " << got.error << ")";

    peer.close();
    EXPECT_TRUE(pump_while_not([&] { return !descriptor_open(handle); })) << "nothing may be left once the peer closed";
    EXPECT_EQ(closing(), 0u);
}

// A peer that neither closes nor writes: on(event::dispose&&) runs at once, and the loop closes the descriptor at
// linger().
TEST_F(CloseAfterPeer, AnAfUnixPeerThatStaysSilentIsClosedAtTheLinger) {
    const unix_socket_path path("close-after-peer-silent");
    qb::io::tcp::listener  listener;
    qb::io::tcp::socket    peer;
    Client                 client;
    client.set_linger(300ms);
    ASSERT_NO_FATAL_FAILURE(connect_unix(client, listener, peer, path));
    const auto handle = client.transport().native_handle();

    const auto start = steady::now(); // before the bound is armed: what this thread waits after that only adds to it
    client.disconnect();
    ASSERT_TRUE(pump_while_not([&] { return client.dispose_events == 1u; })) << "the teardown never ran";
    // Read in on(event::dispose&&), where the linger has just been armed: looked at once the pump has returned, a
    // descriptor its linger has closed since says nothing.
    EXPECT_TRUE(client.descriptor_open_in_dispose) << "the descriptor closed before its peer did or its linger elapsed";
    const bool   closed    = pump_while_not([&] { return !descriptor_open(handle); });
    const double closed_ms = ms_since(start);
    EXPECT_TRUE(closed) << "the descriptor was never closed";
    EXPECT_GE(closed_ms, 300.) << "the descriptor closed before its linger of 300 ms";
    EXPECT_LT(closed_ms, 20000.) << "the descriptor outlived its linger of 300 ms";
    EXPECT_EQ(closing(), 0u);
}
