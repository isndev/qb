/**
 * @file qb/tests/io/system/tcp/destroyed-in-handler.cpp
 * @brief A standalone io object derived from `destructible_in_handlers<T>` may be destroyed in any of its handlers:
 *        nothing of it, its protocol or its dispatch's event is read after the handler that destroyed it, which ends its
 *        dispatch; an object that is not derived from it keeps the rule of 3.3 -- destroyed in `on(event::dispose&&)`
 *        only.
 *
 * Each case destroys the object -- the `reset()` of the `unique_ptr` that owns it -- in one handler, at one place of
 * qb's io code that ran that handler, and runs on to the end of the case: under AddressSanitizer, every place that read
 * the object after such a handler was a heap-use-after-free in 3.3 and before (`on(message)` read by the message counter
 * after it, `on(event::disconnected&&)` by the rest of `dispose()`, `on(event::eof&&)` by the read pass, a handler that
 * threw after it destroyed its object by the frame that contains the exception). The peer is the test: a loopback TCP
 * socket, a UDP socket for the datagram object. The TLS places -- a renegotiation the read drives, a first handshake a
 * write waits for, a held record after a resumed slice -- are in tls/tls-read-wants-write.cpp, with their peer.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup IO
 */

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/async/destructible.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>
#include <qb/io/udp/socket.h>

using namespace std::chrono_literals;

namespace destroyed_in_handler_test {

/// How long a case waits for what must happen: a few loop passes, the bound a loaded host.
constexpr auto kBound = 5000ms;

/// Runs the loop until `done()`, or `budget`: whether `done()` held.
template <typename Pred>
bool
run_until(Pred &&done, std::chrono::milliseconds budget = kBound) {
    const auto deadline = std::chrono::steady_clock::now() + budget;
    while (!done()) {
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        qb::io::async::run(EVRUN_NOWAIT);
    }
    return true;
}

/// A quiet window of loop passes: what must NOT happen is given this long.
void
settle(std::chrono::milliseconds window = 50ms) {
    static_cast<void>(run_until([] { return false; }, window));
}

/// What the handlers saw: kept by the case, which outlives every object.
struct Tally {
    int                      messages       = 0;
    int                      pending_reads  = 0;
    int                      eofs           = 0;
    int                      eoss           = 0;
    int                      pending_writes = 0;
    int                      disconnected   = 0;
    int                      disposed       = 0;
    int                      timers         = 0;
    std::vector<std::string> texts;
};

/// What a handler threw after it destroyed its object.
struct thrown_after_destruction : std::runtime_error {
    using std::runtime_error::runtime_error;
};

using Hook = std::function<void()>;

/// One handler: counted, then the case's hook -- copied first, for it may destroy the object that holds it --, then a
/// throw when the case asked for one. Nothing of the object is read after the hook.
inline void
call(int &count, Hook const &hook_of_the_object, bool const throw_after) {
    ++count;
    const Hook hook = hook_of_the_object;
    if (hook)
        hook();
    if (throw_after)
        throw thrown_after_destruction("a handler threw after its hook");
}

/// The hooks a case gives an object, one per handler, and where a throw follows.
struct Hooks {
    Hook message, pending_read, eof, eos, pending_write, disconnected, dispose, timer;
    bool throw_after_message = false;
    bool throw_after_eof     = false;
    bool throw_after_timer   = false;
    bool pause_on_message    = false; ///< the first message suspends the reading (`pause_reading()`)
};

/// Not derived from `destructible_in_handlers`: the type of 3.3.
struct not_destructible {};

/// A standalone text client over TCP, with an inactivity timer (disarmed until a case arms it): derived from
/// `destructible_in_handlers<TextClient>` when `Destructible`.
template <bool Destructible>
class TextClient
    : public qb::io::async::tcp::client<TextClient<Destructible>, qb::io::transport::tcp>
    , public qb::io::async::with_timeout<TextClient<Destructible>>
    , public std::conditional_t<Destructible, qb::io::async::destructible_in_handlers<TextClient<Destructible>>, not_destructible> {
public:
    using Protocol = qb::protocol::text::command<TextClient>;

    Tally *tally = nullptr;
    Hooks  hooks;

    TextClient()
        : qb::io::async::with_timeout<TextClient>(qb::duration::zero()) {}

    void
    on(typename Protocol::message &&message) {
        tally->texts.emplace_back(message.text);
        if (hooks.pause_on_message && tally->messages == 0)
            this->pause_reading();
        call(tally->messages, hooks.message, hooks.throw_after_message);
    }
    void
    on(qb::io::async::event::pending_read &&) {
        call(tally->pending_reads, hooks.pending_read, false);
    }
    void
    on(qb::io::async::event::eof &&) {
        call(tally->eofs, hooks.eof, hooks.throw_after_eof);
    }
    void
    on(qb::io::async::event::eos &&) {
        call(tally->eoss, hooks.eos, false);
    }
    void
    on(qb::io::async::event::pending_write &&) {
        call(tally->pending_writes, hooks.pending_write, false);
    }
    void
    on(qb::io::async::event::disconnected &&) {
        call(tally->disconnected, hooks.disconnected, false);
    }
    void
    on(qb::io::async::event::dispose &&) {
        call(tally->disposed, hooks.dispose, false);
    }
    void
    on(qb::io::async::event::timer &) {
        call(tally->timers, hooks.timer, hooks.throw_after_timer);
    }

    std::size_t write_cap = 0; ///< non-zero: a write hands the socket this much of the queue at most

    /// The transport's write, or a part of the queue (`write_cap`): io<> calls this class's `write()`.
    [[nodiscard]] int
    write() noexcept {
        auto &queue = this->out();
        if (!queue.size())
            return 0;
        const std::size_t part = write_cap != 0 ? std::min(queue.size(), write_cap) : queue.size();
        const int         ret  = this->transport().write(queue.begin(), part);
        if (ret > 0) {
            if (static_cast<std::size_t>(ret) != queue.size())
                queue.free_front(static_cast<std::size_t>(ret));
            else
                queue.reset();
        }
        return ret;
    }

    /// A function of its own that may destroy the object (`disconnect_now()` runs `on(event::disconnected&&)`): it
    /// holds a frame, and says whether the object was destroyed under it.
    bool
    disconnect_now_was_fatal()
    requires Destructible
    {
        const typename qb::io::async::destructible_in_handlers<TextClient>::frame scope{*this};
        this->disconnect_now();
        return scope.destroyed();
    }
};

using Doomed = TextClient<true>;
using Plain  = TextClient<false>;

// ---- what qb honours, read where the classes are compiled ---------------------------------------------------------
// The shapes qb REFUSES with a message of its own are units that must not compile (unit/build-contracts/
// destructible-in-handlers): a base that is not public, a class derived from the one named to qb's template, a class
// that is no io object, a server's session.

namespace io_detail = qb::io::async::detail;

static_assert(io_detail::destructible_object<Doomed> && io_detail::opt_in_of<Doomed>() == io_detail::opt_in::honoured,
              "the class named to qb's template, derived publicly from destructible_in_handlers<itself>: honoured");
static_assert(!io_detail::destructible_object<Plain>, "a class that is not derived from it has no frame");

/// A class derived from one that opted in: qb's frames are its base's.
class FurtherDerived : public Doomed {};
static_assert(io_detail::destructible_object<FurtherDerived>, "the opt-in of a base is read through it");

/// A class that names ANOTHER class's base: only the class named constructs `destructible_in_handlers<T>`, so this one
/// has no constructor -- it cannot be made, never ignored.
class NamesAnother
    : public qb::io::async::tcp::client<NamesAnother, qb::io::transport::tcp>
    , public qb::io::async::destructible_in_handlers<Doomed> {};
static_assert(!std::is_default_constructible_v<NamesAnother>, "a class that names another's base was constructible");

/// The base behind a class template of the program's, for its parameter: not a direct base of the class named -- no
/// constructor either.
template <typename D>
class Bundle
    : public qb::io::async::tcp::client<D, qb::io::transport::tcp>
    , public qb::io::async::destructible_in_handlers<D> {};
class ThroughABundle : public Bundle<ThroughABundle> {};
static_assert(!std::is_default_constructible_v<ThroughABundle>, "a base that is not a direct base was constructible");

/// The peer: a listener and the one connection it accepts.
struct Peer {
    qb::io::tcp::listener listener;
    qb::io::tcp::socket   sock;
    std::uint16_t         port = 0;

    Peer() {
        EXPECT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
        listener.set_nonblocking(true);
        port = listener.local_endpoint().port();
    }

    [[nodiscard]] bool
    accept() {
        bool accepted = false;
        if (!run_until([&] { return accepted || (accepted = listener.accept(sock) == qb::io::SocketStatus::Done); }))
            return false;
        sock.set_nonblocking(true);
        return true;
    }

    void
    send(std::string const &raw) {
        ASSERT_EQ(sock.write(raw.data(), raw.size()), static_cast<int>(raw.size()));
    }
};

class DestroyedInHandler : public ::testing::Test {
protected:
    Tally tally;
    Peer  peer;

    void
    SetUp() override {
        qb::io::async::init();
    }

    void
    TearDown() override {
        settle(20ms);
        qb::io::async::listener::current.clear();
    }

    template <typename Client>
    std::unique_ptr<Client>
    connected() {
        auto client   = std::make_unique<Client>();
        client->tally = &tally;
        EXPECT_EQ(client->transport().connect_v4("127.0.0.1", peer.port), qb::io::SocketStatus::Done);
        client->start();
        EXPECT_TRUE(peer.accept());
        return client;
    }
};

// ---- on(message): the read pass ----------------------------------------------------------------------------------

TEST_F(DestroyedInHandler, InOnMessageItsOnlyMessage) {
    auto client           = connected<Doomed>();
    client->hooks.message = [&] {
        client.reset();
    };
    peer.send("hello\n");
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the message never came";
    settle();
    EXPECT_EQ(tally.messages, 1);
    EXPECT_EQ(tally.eofs, 0) << "a handler of the dispatch that destroyed it ran";
    EXPECT_EQ(tally.disconnected, 0);
    EXPECT_EQ(tally.disposed, 0);
}

TEST_F(DestroyedInHandler, InOnMessageWithASecondMessageInTheSameRead) {
    auto client           = connected<Doomed>();
    client->hooks.message = [&] {
        client.reset();
    };
    peer.send("first\nsecond\n"); // one write: both in one read
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the message never came";
    settle();
    EXPECT_EQ(tally.messages, 1) << "the second message was handed to a destroyed object";
    ASSERT_EQ(tally.texts.size(), 1u);
    EXPECT_EQ(tally.texts[0], "first");
}

TEST_F(DestroyedInHandler, InOnMessageThatThenThrows) {
    auto client           = connected<Doomed>();
    client->hooks.message = [&] {
        client.reset();
    };
    client->hooks.throw_after_message = true;
    peer.send("hello\nagain\n");
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the message never came";
    settle();
    EXPECT_EQ(tally.messages, 1);
    EXPECT_EQ(tally.disconnected, 0) << "the object its handler destroyed was ended for the throw";
}

TEST_F(DestroyedInHandler, InTheHandlerOfAMessageAResumeSlices) {
    auto client                    = connected<Doomed>();
    client->hooks.pause_on_message = true; // the first message suspends the reading: the second stays in the buffer
    peer.send("one\ntwo\n");
    ASSERT_TRUE(run_until([&] { return tally.messages == 1; })) << "the first message never came";
    settle();
    ASSERT_EQ(tally.messages, 1) << "the case proves nothing: the suspension did not retain the second message";
    client->hooks.message = [&] {
        client.reset();
    };
    client->resume_reading(); // the retained message is sliced from the loop, by a dispatch of its own
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the retained message never came";
    settle();
    EXPECT_EQ(tally.messages, 2);
    EXPECT_EQ(tally.pending_reads, 1) << "the first read retained the second message"; // its pending_read, then none
    EXPECT_EQ(tally.eofs, 0) << "a handler of the dispatch that destroyed it ran";
}

// ---- on(event::eof), on(event::pending_read): after the read pass -------------------------------------------------

TEST_F(DestroyedInHandler, InOnEofAfterItsMessage) {
    auto client       = connected<Doomed>();
    client->hooks.eof = [&] {
        client.reset();
    };
    peer.send("hello\n");
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the eof never came";
    settle();
    EXPECT_EQ(tally.messages, 1);
    EXPECT_EQ(tally.eofs, 1);
    EXPECT_EQ(tally.eoss, 0);
}

TEST_F(DestroyedInHandler, InOnPendingReadAfterAMessageAndAPart) {
    auto client                = connected<Doomed>();
    client->hooks.pending_read = [&] {
        client.reset();
    };
    peer.send("whole\npart");
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the pending read never came";
    settle();
    EXPECT_EQ(tally.messages, 1);
    EXPECT_EQ(tally.pending_reads, 1);
}

TEST_F(DestroyedInHandler, InOnEofThatThenThrows) {
    auto client       = connected<Doomed>();
    client->hooks.eof = [&] {
        client.reset();
    };
    client->hooks.throw_after_eof = true;
    peer.send("hello\n");
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the eof never came";
    settle();
    EXPECT_EQ(tally.eofs, 1);
    EXPECT_EQ(tally.disconnected, 0) << "the object its handler destroyed was ended for the throw";
}

// ---- on(event::eos), on(event::pending_write): the write pass -----------------------------------------------------

TEST_F(DestroyedInHandler, InOnEosOfItsWrite) {
    auto client       = connected<Doomed>();
    client->hooks.eos = [&] {
        client.reset();
    };
    *client << "out\n"; // outside every dispatch: the write pass the loop dispatches writes it
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the eos never came";
    settle();
    EXPECT_EQ(tally.eoss, 1);
    EXPECT_EQ(tally.disconnected, 0);
}

TEST_F(DestroyedInHandler, InOnPendingWriteOfAWriteThatLeftOutputQueued) {
    auto client                 = connected<Doomed>();
    client->hooks.pending_write = [&] {
        client.reset();
    };
    client->write_cap = 4096; // a write hands the socket part of the queue: Windows takes a send whole, or none of it
    client->publish(std::string(std::size_t{64} << 10, 'x'));
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the pending write never came";
    settle();
    EXPECT_EQ(tally.pending_writes, 1);
    EXPECT_EQ(tally.eoss, 0);
}

TEST_F(DestroyedInHandler, InOnEosOfACloseAfterDeliver) {
    auto client       = connected<Doomed>();
    client->hooks.eos = [&] {
        client.reset();
    };
    *client << "last\n";
    client->close_after_deliver(); // the drain: its eos, then the end -- which a destroyed object never reaches
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the eos never came";
    settle();
    EXPECT_EQ(tally.eoss, 1);
    EXPECT_EQ(tally.disconnected, 0);
    EXPECT_EQ(tally.disposed, 0);
}

// ---- on(event::disconnected), on(event::dispose): dispose() ---------------------------------------------------------

TEST_F(DestroyedInHandler, InOnDisconnectedWhenThePeerCloses) {
    auto client                = connected<Doomed>();
    client->hooks.disconnected = [&] {
        client.reset();
    };
    settle();
    peer.sock.close();
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the disconnection never came";
    settle();
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 0) << "on(dispose) ran on a destroyed object";
}

TEST_F(DestroyedInHandler, InOnDisconnectedItsOwnDisconnectDelivers) {
    auto client                = connected<Doomed>();
    client->hooks.disconnected = [&] {
        client.reset();
    };
    settle();
    client->disconnect();
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the disconnection never came";
    settle();
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 0) << "on(dispose) ran on a destroyed object";
}

TEST_F(DestroyedInHandler, InOnDisconnectedUnderAFrameOfItsOwnFunction) {
    auto client                = connected<Doomed>();
    client->hooks.disconnected = [&] {
        client.reset();
    };
    settle();
    Doomed *const raw = client.get();
    EXPECT_TRUE(raw->disconnect_now_was_fatal()) << "the frame of its own function did not see the destruction";
    EXPECT_EQ(client, nullptr);
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 0) << "on(dispose) ran on a destroyed object";
}

TEST_F(DestroyedInHandler, NotDestroyedUnderAFrameOfItsOwnFunctionAndDestroyedLater) {
    auto client = connected<Doomed>();
    settle();
    EXPECT_FALSE(client->disconnect_now_was_fatal()) << "a frame said its object was destroyed when it was not";
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 1);
    client.reset(); // outside every frame: nothing is marked
    settle();
}

TEST_F(DestroyedInHandler, InOnDisposeWhenThePeerCloses) {
    auto client           = connected<Doomed>();
    client->hooks.dispose = [&] {
        client.reset();
    };
    settle();
    peer.sock.close();
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the disposal never came";
    settle();
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 1);
}

TEST_F(DestroyedInHandler, InOnDisposeItsOwnDisconnectLeadsTo) {
    auto client           = connected<Doomed>();
    client->hooks.dispose = [&] {
        client.reset();
    };
    settle();
    client->disconnect();
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the disposal never came";
    settle();
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 1);
}

// ---- its own timer: with_timeout::on(event::timer&) ------------------------------------------------------------------

TEST_F(DestroyedInHandler, InItsTimer) {
    auto client         = connected<Doomed>();
    client->hooks.timer = [&] {
        client.reset();
    };
    client->setTimeout(20ms);
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the timer never fired";
    settle();
    EXPECT_EQ(tally.timers, 1);
    EXPECT_EQ(tally.disconnected, 0);
}

TEST_F(DestroyedInHandler, InItsTimerThatThenThrows) {
    auto client         = connected<Doomed>();
    client->hooks.timer = [&] {
        client.reset();
    };
    client->hooks.throw_after_timer = true;
    client->setTimeout(20ms);
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the timer never fired";
    settle();
    EXPECT_EQ(tally.timers, 1);
    EXPECT_EQ(tally.disconnected, 0) << "the object its handler destroyed was ended for the throw";
}

// ---- an object derived from it that is NOT destroyed, and one that is not derived from it ----------------------------

TEST_F(DestroyedInHandler, NotDestroyedItsDispatchesAndItsTeardownAreThoseOfAnyObject) {
    auto client = connected<Doomed>();
    peer.send("one\ntwo\npart");
    ASSERT_TRUE(run_until([&] { return tally.pending_reads == 1; }));
    *client << "out\n";
    ASSERT_TRUE(run_until([&] { return tally.eoss == 1; }));
    peer.sock.close();
    ASSERT_TRUE(run_until([&] { return tally.disposed == 1; }));
    settle();
    EXPECT_EQ(tally.messages, 2);
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 1);
    EXPECT_FALSE(client->transport().is_open());
}

TEST_F(DestroyedInHandler, NotDerivedFromItDestroyedInOnDisposeWhenThePeerCloses) {
    auto client           = connected<Plain>();
    client->hooks.dispose = [&] {
        client.reset();
    };
    settle();
    peer.sock.close();
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the disposal never came";
    settle();
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 1);
}

TEST_F(DestroyedInHandler, NotDerivedFromItDestroyedInOnDisposeItsOwnDisconnectLeadsTo) {
    auto client           = connected<Plain>();
    client->hooks.dispose = [&] {
        client.reset();
    };
    settle();
    client->disconnect();
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the disposal never came";
    settle();
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 1);
}

// ---- a datagram object: its read pass reads its input after the handlers, its timer goes on after a throw ------------

/// A datagram object over UDP, with an inactivity timer (disarmed until a case arms it), derived from
/// `destructible_in_handlers<DoomedDatagrams>`.
class DoomedDatagrams
    : public qb::io::async::udp::server<DoomedDatagrams>
    , public qb::io::async::with_timeout<DoomedDatagrams>
    , public qb::io::async::destructible_in_handlers<DoomedDatagrams> {
public:
    using Protocol = qb::protocol::text::command<DoomedDatagrams>;

    Tally *tally = nullptr;
    Hooks  hooks;

    DoomedDatagrams()
        : qb::io::async::with_timeout<DoomedDatagrams>(qb::duration::zero()) {}

    void
    on(Protocol::message &&message) {
        tally->texts.emplace_back(message.text);
        call(tally->messages, hooks.message, hooks.throw_after_message);
    }
    void
    on(qb::io::async::event::pending_read &&) {
        call(tally->pending_reads, hooks.pending_read, false);
    }
    void
    on(qb::io::async::event::eof &&) {
        call(tally->eofs, hooks.eof, hooks.throw_after_eof);
    }
    void
    on(qb::io::async::event::disconnected &&) {
        call(tally->disconnected, hooks.disconnected, false);
    }
    void
    on(qb::io::async::event::timer &) {
        call(tally->timers, hooks.timer, hooks.throw_after_timer);
    }
};

class DestroyedInADatagramHandler : public ::testing::Test {
protected:
    Tally                            tally;
    std::unique_ptr<DoomedDatagrams> object;
    qb::io::udp::socket              peer;
    qb::io::endpoint                 to;

    void
    SetUp() override {
        qb::io::async::init();
        object        = std::make_unique<DoomedDatagrams>();
        object->tally = &tally;
        ASSERT_EQ(object->transport().bind_v4(0, "127.0.0.1"), 0);
        to = qb::io::endpoint().as_in("127.0.0.1", object->transport().local_endpoint().port());
        object->start();
        ASSERT_TRUE(peer.init());
        ASSERT_EQ(peer.bind_v4(0, "127.0.0.1"), 0);
    }

    void
    TearDown() override {
        object.reset();
        settle(20ms);
        qb::io::async::listener::current.clear();
    }

    void
    send(std::string const &datagram) {
        ASSERT_EQ(peer.write(datagram.data(), datagram.size(), to), static_cast<int>(datagram.size()));
    }
};

TEST_F(DestroyedInADatagramHandler, InOnMessage) {
    object->hooks.message = [&] {
        object.reset();
    };
    send("one\ntwo\n");
    ASSERT_TRUE(run_until([&] { return object == nullptr; })) << "the datagram never came";
    settle();
    EXPECT_EQ(tally.messages, 1) << "the second message was handed to a destroyed object";
}

TEST_F(DestroyedInADatagramHandler, InOnMessageThatThenThrows) {
    object->hooks.message = [&] {
        object.reset();
    };
    object->hooks.throw_after_message = true;
    send("one\ntwo\n");
    ASSERT_TRUE(run_until([&] { return object == nullptr; })) << "the datagram never came";
    settle();
    EXPECT_EQ(tally.messages, 1);
}

TEST_F(DestroyedInADatagramHandler, InOnEofOfItsDatagram) {
    object->hooks.eof = [&] {
        object.reset();
    };
    send("one\n");
    ASSERT_TRUE(run_until([&] { return object == nullptr; })) << "the eof never came";
    settle();
    EXPECT_EQ(tally.messages, 1);
    EXPECT_EQ(tally.eofs, 1);
}

TEST_F(DestroyedInADatagramHandler, InItsTimerThatThenThrows) {
    object->hooks.timer = [&] {
        object.reset();
    };
    object->hooks.throw_after_timer = true;
    object->setTimeout(20ms);
    ASSERT_TRUE(run_until([&] { return object == nullptr; })) << "the timer never fired";
    settle();
    EXPECT_EQ(tally.timers, 1);
}

} // namespace destroyed_in_handler_test
