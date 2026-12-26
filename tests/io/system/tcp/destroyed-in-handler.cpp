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
 * socket, a UDP socket for the datagram objects (`udp::server` and `udp::client`). The TLS places -- a renegotiation the
 * read drives, a first handshake a write waits for, a held record after a resumed slice, `on(event::handshake&&)` -- are
 * in tls/tls-read-wants-write.cpp, with their peer.
 *
 * Beside the places: a throw after the destruction in every handler; `dispose()` as the outermost frame
 * (`disconnect_now()` from outside every dispatch); a handler that ends the object at once (`disconnect_now()`) and is
 * destroyed in the `on(event::disconnected&&)` it runs; a handler that runs the loop again, the object destroyed by the
 * nested dispatch; a new object built by the handler, at the address of the destroyed one too; a shared owner; a dispatch
 * its loop killed; and what holds the frames themselves -- every handler runs under one, none stays in the object.
 *
 * And the code of the program qb runs for the object outside its handlers, each place a use-after-free under
 * AddressSanitizer (or the assertion of the protocol list, in a build with assertions) before it held a frame: a
 * protocol's destructor that destroys the object, or runs the loop in which its timer does -- the protocols a dispatch
 * retired, ended as it returns (a read pass, a slice a resume asked for), those a clear or a reconnect's reset ends at
 * once, those the end of a pass ends --, and the call a pass is held across; the base written virtual; and the log line
 * of a teardown hook that destroyed its object, then threw.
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
#include <new>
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

#include "../../shared/loop_kill.h"
#include "../../shared/own_log.h"

using namespace std::chrono_literals;

namespace destroyed_in_handler_test {

/// How long a case waits for what must happen: a few loop passes, the bound one only a hang reaches.
constexpr auto kBound = 30s;

/// The passes a wait still runs once its bound has elapsed, and the least a quiet window runs, whatever the clock says:
/// a thread its host stopped for all of that time has run none in it.
constexpr int kLeastPasses = 100;

/// Runs the loop until `done()`, or for `kBound` and `kLeastPasses` more, each looked at: whether `done()` held.
template <typename Pred>
bool
run_until(Pred &&done) {
    const auto deadline = std::chrono::steady_clock::now() + kBound;
    for (int late = 0; !done();) {
        if (std::chrono::steady_clock::now() >= deadline && ++late > kLeastPasses)
            return false;
        qb::io::async::run(EVRUN_NOWAIT);
    }
    return true;
}

/// A quiet window of loop passes: what must NOT happen is given this long, and `kLeastPasses` passes at least.
void
settle(std::chrono::milliseconds window = 50ms) {
    const auto deadline = std::chrono::steady_clock::now() + window;
    for (int pass = 0; pass < kLeastPasses || std::chrono::steady_clock::now() < deadline; ++pass)
        qb::io::async::run(EVRUN_NOWAIT);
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
    bool throw_after_message       = false;
    bool throw_after_pending_read  = false;
    bool throw_after_eof           = false;
    bool throw_after_eos           = false;
    bool throw_after_pending_write = false;
    bool throw_after_disconnected  = false;
    bool throw_after_dispose       = false;
    bool throw_after_timer         = false;
    bool pause_on_message          = false; ///< the first message suspends the reading (`pause_reading()`)
};

/// Whether a frame of `object` is on the stack: what qb's io functions hold around every handler they run.
template <typename Object>
[[nodiscard]] bool
framed(Object const &object) noexcept {
    return qb::io::async::detail::handler_frame_access::framed(object);
}

/// Not derived from `destructible_in_handlers`: the type of 3.3.
struct not_destructible {};

/// The notification handlers of a dispatch a client declares beside `on(message)`. qb compiles the test of a frame's
/// mark after one of its functions only where the class declares a handler that function runs: a class that declares
/// ONE of them is the witness of each.
enum handlers : unsigned {
    h_pending_read  = 1u,
    h_eof           = 2u,
    h_eos           = 4u,
    h_pending_write = 8u,
    h_all           = 15u,
};

/// Limit a single send on the test socket so the real stream transport has to keep a tail,
/// even on systems that normally take the entire write.
class LimitedSocket : public qb::io::tcp::socket {
public:
    std::size_t write_cap = 0;
    int
    write(const void *data, std::size_t size) const noexcept {
        return qb::io::tcp::socket::write(data, write_cap ? std::min(size, write_cap) : size);
    }
};

class LimitedTransport : public qb::io::stream<LimitedSocket> {
public:
    static constexpr bool
    is_secure() noexcept {
        return false;
    }
};

/// A standalone text client over TCP, with an inactivity timer (disarmed until a case arms it): derived from
/// `destructible_in_handlers<TextClient>` when `Destructible`, and declaring the handlers of `Handlers`.
template <bool Destructible, unsigned Handlers = h_all>
class TextClient
    : public qb::io::async::tcp::client<TextClient<Destructible, Handlers>, LimitedTransport>
    , public qb::io::async::with_timeout<TextClient<Destructible, Handlers>>
    , public std::conditional_t<Destructible, qb::io::async::destructible_in_handlers<TextClient<Destructible, Handlers>>, not_destructible> {
public:
    using Protocol = qb::protocol::text::command<TextClient>;

    Tally *tally = nullptr;
    Hooks  hooks;
    int    pendingWrite = 0; ///< An application's own name: what is left queued is the transport's to say.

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
    on(qb::io::async::event::pending_read &&)
    requires((Handlers & h_pending_read) != 0)
    {
        call(tally->pending_reads, hooks.pending_read, hooks.throw_after_pending_read);
    }
    void
    on(qb::io::async::event::eof &&)
    requires((Handlers & h_eof) != 0)
    {
        call(tally->eofs, hooks.eof, hooks.throw_after_eof);
    }
    void
    on(qb::io::async::event::eos &&)
    requires((Handlers & h_eos) != 0)
    {
        call(tally->eoss, hooks.eos, hooks.throw_after_eos);
    }
    void
    on(qb::io::async::event::pending_write &&event)
    requires((Handlers & h_pending_write) != 0)
    {
        EXPECT_EQ(event.bytes, this->out().size());
        call(tally->pending_writes, hooks.pending_write, hooks.throw_after_pending_write);
    }
    void
    on(qb::io::async::event::disconnected &&) {
        call(tally->disconnected, hooks.disconnected, hooks.throw_after_disconnected);
    }
    void
    on(qb::io::async::event::dispose &&) {
        call(tally->disposed, hooks.dispose, hooks.throw_after_dispose);
    }
    void
    on(qb::io::async::event::timer &) {
        call(tally->timers, hooks.timer, hooks.throw_after_timer);
    }

    /// `disconnect_now()` -- protected -- with no frame of this class's own: called from outside every dispatch,
    /// `dispose()` is the outermost frame of the object.
    void
    end_now() {
        this->disconnect_now();
    }

    /// What libev's fd_kill() does to the watcher of a descriptor its backend refused: stops it, and feeds it an error
    /// with a readability and a writability.
    void
    killed_as_fd_kill_does() noexcept {
        qb::io::test::plant_the_loops_kill(this->qb::io::async::io<TextClient>::_async_event); // the io's, not the timer's
    }

    /// What the io watcher asks its loop for -- `EV_READ`, `EV_WRITE` or both.
    [[nodiscard]] int
    watched() noexcept {
        return this->qb::io::async::io<TextClient>::_async_event.events & (EV_READ | EV_WRITE);
    }

    /// Whether the io watcher is started.
    [[nodiscard]] bool
    watching() noexcept {
        return this->qb::io::async::io<TextClient>::_async_event.is_active();
    }

    /// The octets of its output queue, and of its input buffer.
    [[nodiscard]] std::size_t
    queued() noexcept {
        return this->out().size();
    }
    [[nodiscard]] std::size_t
    buffered() noexcept {
        return this->in().size();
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

    /// A function of its own that holds a frame and destroys nothing: whether its frame says so.
    bool
    a_frame_of_its_own_saw_nothing()
    requires Destructible
    {
        const typename qb::io::async::destructible_in_handlers<TextClient>::frame scope{*this};
        return !scope.destroyed();
    }
};

using Doomed = TextClient<true>;
using Plain  = TextClient<false>;

/// Opted in, and declaring one notification handler.
using OnlyPendingRead  = TextClient<true, h_pending_read>;
using OnlyEof          = TextClient<true, h_eof>;
using OnlyEos          = TextClient<true, h_eos>;
using OnlyPendingWrite = TextClient<true, h_pending_write>;
static_assert(qb::has_on<OnlyEof, qb::io::async::event::eof> && !qb::has_on<OnlyEof, qb::io::async::event::pending_read>
                  && !qb::has_on<OnlyEof, qb::io::async::event::eos> && !qb::has_on<OnlyEof, qb::io::async::event::pending_write>,
              "a class that declares on(event::eof&&) alone declares none of the three others");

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

/// The base of `destructible_in_handlers<T>` -- a name of `detail` -- derived from directly: no constructor either (and
/// a unit that makes one does not compile: unit/build-contracts/destructible-in-handlers/detail-base.cpp).
class DetailSpelled
    : public qb::io::async::tcp::client<DetailSpelled, qb::io::transport::tcp>
    , public io_detail::handler_destructible {};
static_assert(!std::is_default_constructible_v<DetailSpelled>, "a class derived from handler_destructible was constructible");

/// The base written virtual: honoured, as the base written otherwise -- the class named still constructs it.
class VirtualBase
    : public qb::io::async::tcp::client<VirtualBase, qb::io::transport::tcp>
    , public virtual qb::io::async::destructible_in_handlers<VirtualBase> {
public:
    using Protocol = qb::protocol::text::command<VirtualBase>;

    Tally *tally = nullptr;
    Hooks  hooks;

    void
    on(Protocol::message &&message) {
        tally->texts.emplace_back(message.text);
        call(tally->messages, hooks.message, hooks.throw_after_message);
    }
    void
    on(qb::io::async::event::disconnected &&) {
        call(tally->disconnected, hooks.disconnected, hooks.throw_after_disconnected);
    }
    void
    on(qb::io::async::event::dispose &&) {
        call(tally->disposed, hooks.dispose, hooks.throw_after_dispose);
    }
};
static_assert(io_detail::destructible_object<VirtualBase> && io_detail::opt_in_of<VirtualBase>() == io_detail::opt_in::honoured,
              "the base written virtual: honoured");

// A further derived class would have to construct the virtual base itself. Only VirtualBase may do so.
class AfterVirtual : public VirtualBase {};
static_assert(std::is_default_constructible_v<VirtualBase> && !std::is_default_constructible_v<AfterVirtual>);
static_assert(std::is_default_constructible_v<FurtherDerived>, "a non-virtual opt-in permits further derivation");

// ---- the code of the program qb runs for an object outside its handlers: its protocols' destructors -----------------

/// What a protocol's destructor runs (`HookedText`): set by a case, taken by the first destructor that runs. Not a
/// member of the object: a protocol is also destroyed with its object, after the object's own members.
Hook protocol_destroyed;

/// The text protocol whose destructor runs `protocol_destroyed`: the code of the program qb runs when it ends a
/// protocol -- one a dispatch retired, one a clear, a reconnect's reset or the end of a pass ends.
template <typename IO>
class HookedText : public qb::protocol::text::basic_text<IO, std::string, '\n'> {
public:
    using qb::protocol::text::basic_text<IO, std::string, '\n'>::basic_text;
    ~HookedText() override {
        if (auto hook = std::exchange(protocol_destroyed, nullptr))
            hook();
    }
};

/// A standalone text client over TCP that opted in, with an inactivity timer (disarmed until a case arms it), whose
/// protocol's destructor runs `protocol_destroyed`, and functions of its own that end its protocols.
class Retiring
    : public qb::io::async::tcp::client<Retiring, qb::io::transport::tcp>
    , public qb::io::async::with_timeout<Retiring>
    , public qb::io::async::destructible_in_handlers<Retiring> {
public:
    using Protocol = HookedText<Retiring>;

    Tally *tally = nullptr;
    Hooks  hooks;

    Retiring()
        : qb::io::async::with_timeout<Retiring>(qb::duration::zero()) {}

    void
    on(Protocol::message &&message) {
        tally->texts.emplace_back(message.text);
        if (hooks.pause_on_message && tally->messages == 0)
            this->pause_reading();
        call(tally->messages, hooks.message, hooks.throw_after_message);
    }
    void
    on(qb::io::async::event::eof &&) {
        call(tally->eofs, hooks.eof, hooks.throw_after_eof);
    }
    void
    on(qb::io::async::event::disconnected &&) {
        call(tally->disconnected, hooks.disconnected, hooks.throw_after_disconnected);
    }
    void
    on(qb::io::async::event::dispose &&) {
        call(tally->disposed, hooks.dispose, hooks.throw_after_dispose);
    }
    void
    on(qb::io::async::event::timer &) {
        call(tally->timers, hooks.timer, hooks.throw_after_timer);
    }

    /// A second protocol switched in: two owned, which a clear ends one after the other.
    void
    switch_again() {
        ASSERT_NE(this->switch_protocol<Protocol>(*this), nullptr);
    }

    /// Return a pass made under a frame that ends as this function returns. The bad nesting must be caught there.
    [[nodiscard]] auto
    pass_past_its_frame() {
        const frame outer{*this};
        return this->protocol_pass();
    }

    /// A pass held across `disconnect_now()`, whose `dispose()` runs `on(event::disconnected&&)`. Nothing of the object
    /// is read after the pass ends.
    void
    disconnect_now_under_a_pass() {
        const auto pass = this->protocol_pass();
        this->disconnect_now();
    }

    /// A clear under a pass: its protocols retired, ended by the pass's end. Nothing of the object is read after it.
    void
    clear_under_a_pass() {
        const auto pass = this->protocol_pass();
        this->clear_protocols();
    }

    /// `reset_for_reconnect()` -- protected --, as a client that reconnects calls it. Nothing of the object is read after.
    void
    reset_to_reconnect() {
        this->reset_for_reconnect();
    }

    /// A clear under a pass, with nothing destroyed: whether the pass held it -- no protocol ended before the pass's end
    /// -- and whether a frame of the object stays in it once the pass has ended.
    [[nodiscard]] bool
    a_pass_ended_its_clear_and_left_no_frame(int const &ended) {
        {
            const auto pass = this->protocol_pass();
            this->clear_protocols();
            if (ended != 0)
                return false;
        }
        return ended == 1 && !framed(*this);
    }
};
static_assert(io_detail::destructible_object<Retiring>);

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
        protocol_destroyed = nullptr;
    }

    void
    TearDown() override {
        settle(20ms);
        qb::io::async::listener::current.clear();
        protocol_destroyed = nullptr;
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
    client->transport().write_cap = 4096; // a write hands the socket part of the queue: Windows takes a send whole, or none of it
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

// ---- a class that declares ONE of these handlers: the mark is tested after the function that runs it ---------------
// Each of these declares a handler the three others do not. A test compiled for the wrong handler goes on with a destroyed
// object: after the read, it asks the object what it has queued; after the write it reads nothing of the object but for a
// dispatch its loop killed, which sets the object's error -- so the two write cases are dispatches the loop killed.

TEST_F(DestroyedInHandler, InOnEofTheOneNotificationItsClassDeclares) {
    auto client       = connected<OnlyEof>();
    client->hooks.eof = [&] {
        client.reset();
    };
    peer.send("hello\n");
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the eof never came";
    settle();
    EXPECT_EQ(tally.messages, 1);
    EXPECT_EQ(tally.eofs, 1);
}

TEST_F(DestroyedInHandler, InOnPendingReadTheOneNotificationItsClassDeclares) {
    auto client                = connected<OnlyPendingRead>();
    client->hooks.pending_read = [&] {
        client.reset();
    };
    peer.send("whole\npart");
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the pending read never came";
    settle();
    EXPECT_EQ(tally.messages, 1);
    EXPECT_EQ(tally.pending_reads, 1);
}

TEST_F(DestroyedInHandler, InOnEosTheOneNotificationItsClassDeclaresOfADispatchItsLoopKilled) {
    auto client       = connected<OnlyEos>();
    client->hooks.eos = [&] {
        client.reset();
    };
    settle();
    *client << "out\n";               // queued: the killed dispatch writes it, the socket takes it, the queue is empty
    client->killed_as_fd_kill_does(); // the watcher stopped, an error fed with a readability and a writability
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the eos never came";
    settle();
    EXPECT_EQ(tally.eoss, 1);
    EXPECT_EQ(tally.disconnected, 0);
}

TEST_F(DestroyedInHandler, InOnPendingWriteTheOneNotificationItsClassDeclaresOfADispatchItsLoopKilled) {
    auto client                 = connected<OnlyPendingWrite>();
    client->hooks.pending_write = [&] {
        client.reset();
    };
    settle();
    client->transport().write_cap = 4096; // a write hands the socket part of the queue
    client->publish(std::string(std::size_t{64} << 10, 'x'));
    client->killed_as_fd_kill_does(); // the killed dispatch writes a part, and tells what is left
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the pending write never came";
    settle();
    EXPECT_EQ(tally.pending_writes, 1);
    EXPECT_EQ(tally.disconnected, 0);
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

// ---- a throw after the destruction, in each of the other handlers ---------------------------------------------------

TEST_F(DestroyedInHandler, InOnPendingReadThatThenThrows) {
    auto client                = connected<Doomed>();
    client->hooks.pending_read = [&] {
        client.reset();
    };
    client->hooks.throw_after_pending_read = true;
    peer.send("whole\npart");
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the pending read never came";
    settle();
    EXPECT_EQ(tally.pending_reads, 1);
    EXPECT_EQ(tally.disconnected, 0) << "the object its handler destroyed was ended for the throw";
}

TEST_F(DestroyedInHandler, InOnEosThatThenThrows) {
    auto client       = connected<Doomed>();
    client->hooks.eos = [&] {
        client.reset();
    };
    client->hooks.throw_after_eos = true;
    *client << "out\n";
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the eos never came";
    settle();
    EXPECT_EQ(tally.eoss, 1);
    EXPECT_EQ(tally.disconnected, 0) << "the object its handler destroyed was ended for the throw";
}

TEST_F(DestroyedInHandler, InOnEosOfACloseAfterDeliverThatThenThrows) {
    auto client       = connected<Doomed>();
    client->hooks.eos = [&] {
        client.reset();
    };
    client->hooks.throw_after_eos = true;
    *client << "last\n";
    client->close_after_deliver();
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the eos never came";
    settle();
    EXPECT_EQ(tally.eoss, 1);
    EXPECT_EQ(tally.disconnected, 0) << "the object its handler destroyed was ended for the throw";
}

TEST_F(DestroyedInHandler, InOnPendingWriteThatThenThrows) {
    auto client                 = connected<Doomed>();
    client->hooks.pending_write = [&] {
        client.reset();
    };
    client->hooks.throw_after_pending_write = true;
    client->transport().write_cap           = 4096;
    client->publish(std::string(std::size_t{64} << 10, 'x'));
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the pending write never came";
    settle();
    EXPECT_EQ(tally.pending_writes, 1);
    EXPECT_EQ(tally.disconnected, 0) << "the object its handler destroyed was ended for the throw";
}

TEST_F(DestroyedInHandler, InOnDisconnectedThatThenThrowsWhenThePeerCloses) {
    auto client                = connected<Doomed>();
    client->hooks.disconnected = [&] {
        client.reset();
    };
    client->hooks.throw_after_disconnected = true;
    settle();
    peer.sock.close();
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the disconnection never came";
    settle();
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 0) << "on(dispose) ran on a destroyed object";
}

TEST_F(DestroyedInHandler, InOnDisposeThatThenThrowsWhenThePeerCloses) {
    auto client           = connected<Doomed>();
    client->hooks.dispose = [&] {
        client.reset();
    };
    client->hooks.throw_after_dispose = true;
    settle();
    peer.sock.close();
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the disposal never came";
    settle();
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 1);
}

// ---- dispose() as the outermost frame: disconnect_now() from outside every dispatch ----------------------------------

TEST_F(DestroyedInHandler, InOnDisconnectedOfADisconnectNowFromOutsideEveryDispatch) {
    auto client                = connected<Doomed>();
    client->hooks.disconnected = [&] {
        client.reset();
    };
    settle();
    client.get()->end_now(); // no frame of the object on the stack: dispose() makes the only one
    EXPECT_EQ(client, nullptr);
    settle();
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 0) << "on(dispose) ran on a destroyed object";
}

TEST_F(DestroyedInHandler, InOnDisconnectedThatThenThrowsOfADisconnectNowFromOutsideEveryDispatch) {
    auto client                = connected<Doomed>();
    client->hooks.disconnected = [&] {
        client.reset();
    };
    client->hooks.throw_after_disconnected = true;
    settle();
    client.get()->end_now();
    EXPECT_EQ(client, nullptr);
    settle();
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 0) << "on(dispose) ran on a destroyed object";
}

TEST_F(DestroyedInHandler, InOnDisposeThatThenThrowsOfADisconnectNowFromOutsideEveryDispatch) {
    auto client           = connected<Doomed>();
    client->hooks.dispose = [&] {
        client.reset();
    };
    client->hooks.throw_after_dispose = true;
    settle();
    client.get()->end_now();
    EXPECT_EQ(client, nullptr);
    settle();
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 1);
}

TEST_F(DestroyedInHandler, NotDestroyedByADisconnectNowFromOutsideEveryDispatchAndDestroyedLater) {
    auto client = connected<Doomed>();
    settle();
    client->end_now();
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 1);
    EXPECT_FALSE(framed(*client)) << "dispose() left its frame in the object";
    client.reset(); // outside every frame: nothing is marked
    settle();
}

// ---- a handler that ends the object at once: dispose() under the dispatch that ran the handler -----------------------

TEST_F(DestroyedInHandler, InOnDisconnectedOfADisconnectNowItsEosMakes) {
    auto client                = connected<Doomed>();
    client->hooks.disconnected = [&] {
        client.reset();
    };
    client->hooks.eos = [&] {
        client.get()->end_now();
    };
    *client << "out\n";
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the eos never came";
    settle();
    EXPECT_EQ(tally.eoss, 1);
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 0) << "on(dispose) ran on a destroyed object";
}

TEST_F(DestroyedInHandler, InOnDisconnectedOfADisconnectNowItsEofMakesThatThenThrows) {
    auto client                = connected<Doomed>();
    client->hooks.disconnected = [&] {
        client.reset();
    };
    client->hooks.eof = [&] {
        client.get()->end_now();
    };
    client->hooks.throw_after_eof = true;
    peer.send("hello\n");
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the eof never came";
    settle();
    EXPECT_EQ(tally.eofs, 1);
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 0) << "on(dispose) ran on a destroyed object";
}

TEST_F(DestroyedInHandler, InOnDisconnectedOfADisconnectNowItsTimerMakesThatThenThrows) {
    auto client                = connected<Doomed>();
    client->hooks.disconnected = [&] {
        client.reset();
    };
    client->hooks.timer = [&] {
        client.get()->end_now();
    };
    client->hooks.throw_after_timer = true;
    client->setTimeout(20ms);
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the timer never fired";
    settle();
    EXPECT_EQ(tally.timers, 1);
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 0) << "on(dispose) ran on a destroyed object";
}

// Three frames of the object on the stack -- the dispatch's, its own function's, dispose()'s --: each sees the destruction.
TEST_F(DestroyedInHandler, InOnDisconnectedUnderTheDispatchAFrameOfItsOwnFunctionAndDispose) {
    auto client                = connected<Doomed>();
    client->hooks.disconnected = [&] {
        client.reset();
    };
    bool fatal        = false;
    client->hooks.eos = [&] {
        fatal = client.get()->disconnect_now_was_fatal();
    };
    *client << "out\n";
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the eos never came";
    settle();
    EXPECT_TRUE(fatal) << "the frame of its own function, between the dispatch's and dispose()'s, did not see the destruction";
    EXPECT_EQ(tally.eoss, 1);
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 0) << "on(dispose) ran on a destroyed object";
}

// ---- a handler that runs the loop again: the object destroyed by a handler of the NESTED dispatch --------------------

TEST_F(DestroyedInHandler, InOnMessageOfTheDispatchALoopRunOfItsEosMakes) {
    auto client           = connected<Doomed>();
    client->hooks.message = [&] {
        client.reset();
    };
    client->hooks.eos = [&] {
        peer.send("nested\n");
        ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the nested dispatch never came";
    };
    *client << "out\n";
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the eos never came";
    settle();
    EXPECT_EQ(tally.eoss, 1);
    EXPECT_EQ(tally.messages, 1);
    EXPECT_EQ(tally.disconnected, 0);
}

TEST_F(DestroyedInHandler, InItsTimerOfALoopRunItsMessageMakes) {
    auto client         = connected<Doomed>();
    client->hooks.timer = [&] {
        client.reset();
    };
    Doomed *const raw     = client.get();
    client->hooks.message = [&, raw] {
        raw->setTimeout(10ms);
        ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the nested timer never fired";
    };
    peer.send("one\ntwo\n");
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the message never came";
    settle();
    EXPECT_EQ(tally.messages, 1) << "the second message was handed to a destroyed object";
    EXPECT_EQ(tally.timers, 1);
    EXPECT_EQ(tally.disconnected, 0);
}

TEST_F(DestroyedInHandler, InItsTimerOfALoopRunItsMessageMakesThatThenThrows) {
    auto client         = connected<Doomed>();
    client->hooks.timer = [&] {
        client.reset();
    };
    client->hooks.throw_after_message = true;
    Doomed *const raw                 = client.get();
    client->hooks.message             = [&, raw] {
        raw->setTimeout(10ms);
        ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the nested timer never fired";
    };
    peer.send("one\ntwo\n");
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the message never came";
    settle();
    EXPECT_EQ(tally.messages, 1) << "the second message was handed to a destroyed object";
    EXPECT_EQ(tally.timers, 1);
    EXPECT_EQ(tally.disconnected, 0) << "the object a nested handler destroyed was ended for the throw";
}

TEST_F(DestroyedInHandler, InOnMessageOfTheDispatchALoopRunOfItsTimerMakesThatThenThrows) {
    auto client           = connected<Doomed>();
    client->hooks.message = [&] {
        client.reset();
    };
    client->hooks.throw_after_timer = true;
    client->hooks.timer             = [&] {
        peer.send("nested\n");
        ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the nested dispatch never came";
    };
    client->setTimeout(10ms);
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the timer never fired";
    settle();
    EXPECT_EQ(tally.timers, 1);
    EXPECT_EQ(tally.messages, 1);
    EXPECT_EQ(tally.disconnected, 0) << "the object a nested handler destroyed was ended for the throw";
}

// ---- a new object built by the handler that destroyed its own ---------------------------------------------------------

TEST_F(DestroyedInHandler, InOnMessageWhichBuildsANewObject) {
    auto  client = connected<Doomed>();
    Peer  second_peer;
    Tally second_tally;
    bool  rebuilt         = false;
    client->hooks.message = [&] {
        client.reset();
        client        = std::make_unique<Doomed>();
        client->tally = &second_tally;
        EXPECT_EQ(client->transport().connect_v4("127.0.0.1", second_peer.port), qb::io::SocketStatus::Done);
        client->start();
        rebuilt = true;
    };
    peer.send("first\nsecond\n");
    ASSERT_TRUE(run_until([&] { return rebuilt; })) << "the message never came";
    ASSERT_TRUE(second_peer.accept());
    settle();
    EXPECT_EQ(tally.messages, 1) << "the second message of the destroyed object's read was handed on";
    EXPECT_EQ(second_tally.messages, 0) << "the new object was handed the destroyed one's input";
    EXPECT_EQ(second_tally.disconnected, 0) << "the new object was ended by the destroyed one's dispatch";
    second_peer.send("to-the-new-one\n");
    ASSERT_TRUE(run_until([&] { return second_tally.messages == 1; })) << "the new object is deaf";
    second_peer.sock.close(); // and it ends as any object
    ASSERT_TRUE(run_until([&] { return second_tally.disposed == 1; })) << "the new object's end never came";
    EXPECT_EQ(second_tally.disconnected, 1);
}

/// Storage of the case's own: an object destroyed in it and one built in it are at one address.
struct OneAddress {
    alignas(Doomed) unsigned char bytes[sizeof(Doomed)];

    [[nodiscard]] Doomed *
    build(Tally &tally, std::uint16_t const port) {
        auto *const made = ::new (static_cast<void *>(bytes)) Doomed();
        made->tally      = &tally;
        EXPECT_EQ(made->transport().connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
        made->start();
        return made;
    }
};

// The frames of the destroyed object are still on the stack when the new one is built where it was: they read their
// own mark, never the object at that address, and leave nothing in it.
TEST_F(DestroyedInHandler, InOnMessageWhichBuildsANewObjectAtItsAddress) {
    static OneAddress place;
    Doomed           *client = place.build(tally, peer.port);
    ASSERT_TRUE(peer.accept());
    Peer    second_peer;
    Tally   second_tally;
    Doomed *second        = nullptr;
    client->hooks.message = [&] {
        client->~Doomed();
        client = nullptr;
        second = place.build(second_tally, second_peer.port);
    };
    peer.send("first\nsecond\n");
    ASSERT_TRUE(run_until([&] { return second != nullptr; })) << "the message never came";
    ASSERT_TRUE(second_peer.accept());
    settle();
    EXPECT_EQ(tally.messages, 1);
    EXPECT_EQ(second_tally.messages, 0) << "the new object was handed the destroyed one's input";
    EXPECT_EQ(second_tally.eofs, 0) << "the new object was told the end of the destroyed one's read";
    EXPECT_EQ(second_tally.disconnected, 0) << "the new object was ended by the destroyed one's dispatch";
    EXPECT_FALSE(framed(*second)) << "the destroyed object's dispatch left a frame in the new one";
    EXPECT_TRUE(second->transport().is_open());
    second->hooks.message = [&] { // destroyed in a handler in its turn
        second->~Doomed();
        second = nullptr;
    };
    second_peer.send("again\nand-again\n");
    ASSERT_TRUE(run_until([&] { return second == nullptr; })) << "the new object is deaf";
    settle();
    EXPECT_EQ(second_tally.messages, 1) << "the second message was handed to a destroyed object";
}

TEST_F(DestroyedInHandler, InOnDisconnectedWhichBuildsANewObjectAtItsAddress) {
    static OneAddress place;
    Doomed           *client = place.build(tally, peer.port);
    ASSERT_TRUE(peer.accept());
    Peer    second_peer;
    Tally   second_tally;
    Doomed *second             = nullptr;
    client->hooks.disconnected = [&] {
        client->~Doomed();
        client = nullptr;
        second = place.build(second_tally, second_peer.port);
    };
    settle();
    peer.sock.close();
    ASSERT_TRUE(run_until([&] { return second != nullptr; })) << "the disconnection never came";
    ASSERT_TRUE(second_peer.accept());
    settle();
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 0) << "on(dispose) ran for a destroyed object";
    EXPECT_EQ(second_tally.disconnected, 0) << "the new object was ended by the destroyed one's dispose()";
    EXPECT_EQ(second_tally.disposed, 0) << "the new object was told the destroyed one's disposal";
    EXPECT_FALSE(framed(*second)) << "the destroyed object's dispose() left a frame in the new one";
    EXPECT_TRUE(second->transport().is_open()) << "the new object's socket was closed by the destroyed one's dispose()";
    second_peer.send("to-the-new-one\n");
    EXPECT_TRUE(run_until([&] { return second_tally.messages == 1; })) << "the new object is deaf";
    second->~Doomed();
}

// ---- a shared owner: the dispatch holds a share for its length, the last one is dropped as it ends -------------------

/// A standalone client its owner holds by `shared_ptr`: the io dispatch keeps a share of it, so a handler that drops
/// the owner's does not destroy it there -- the dispatch's own share does, at its end.
class SharedDoomed
    : public qb::io::async::tcp::client<SharedDoomed, qb::io::transport::tcp>
    , public std::enable_shared_from_this<SharedDoomed>
    , public qb::io::async::destructible_in_handlers<SharedDoomed> {
public:
    using Protocol = qb::protocol::text::command<SharedDoomed>;

    Tally *tally = nullptr;
    Hooks  hooks;

    void
    on(Protocol::message &&) {
        call(tally->messages, hooks.message, hooks.throw_after_message);
    }
    void
    on(qb::io::async::event::eof &&) {
        call(tally->eofs, hooks.eof, false);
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
    end_now() {
        this->disconnect_now();
    }
};

TEST_F(DestroyedInHandler, ASharedOwnerDropsItsShareInOnMessage) {
    auto client   = std::make_shared<SharedDoomed>();
    client->tally = &tally;
    ASSERT_EQ(client->transport().connect_v4("127.0.0.1", peer.port), qb::io::SocketStatus::Done);
    client->start();
    ASSERT_TRUE(peer.accept());
    std::weak_ptr<SharedDoomed> watched = client;
    client->hooks.message               = [&] {
        client.reset();
    };
    peer.send("one\ntwo\n");
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the message never came";
    settle();
    EXPECT_TRUE(watched.expired()) << "the dispatch's share outlived it";
    EXPECT_EQ(tally.messages, 2) << "the dispatch held a share: its read pass went on";
}

TEST_F(DestroyedInHandler, ASharedOwnerDropsItsShareInOnDisconnectedOfADisconnectNowFromOutsideEveryDispatch) {
    auto client   = std::make_shared<SharedDoomed>();
    client->tally = &tally;
    ASSERT_EQ(client->transport().connect_v4("127.0.0.1", peer.port), qb::io::SocketStatus::Done);
    client->start();
    ASSERT_TRUE(peer.accept());
    client->hooks.disconnected = [&] {
        client.reset(); // the last share: no dispatch holds one
    };
    settle();
    client.get()->end_now();
    EXPECT_EQ(client, nullptr);
    settle();
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 0) << "on(dispose) ran on a destroyed object";
}

// ---- a dispatch its loop killed: the loop's error is read from the event after the write, never after a destruction ----

TEST_F(DestroyedInHandler, InOnEosOfTheWriteOfADispatchItsLoopKilled) {
    auto client       = connected<Doomed>();
    client->hooks.eos = [&] {
        client.reset();
    };
    settle();
    *client << "out\n";               // queued: the killed dispatch writes it, the socket takes it, the queue is empty
    client->killed_as_fd_kill_does(); // the watcher stopped, an error fed with a readability and a writability
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the eos never came";
    settle();
    EXPECT_EQ(tally.eoss, 1);
    EXPECT_EQ(tally.disconnected, 0) << "a destroyed object was ended for the loop's error";
    EXPECT_EQ(tally.disposed, 0);
}

TEST_F(DestroyedInHandler, NotDestroyedADispatchItsLoopKilledEndsItAfterItsWrite) {
    auto client = connected<Doomed>();
    settle();
    *client << "out\n";
    client->killed_as_fd_kill_does();
    ASSERT_TRUE(run_until([&] { return tally.disposed == 1; })) << "the loop's kill never ended the object";
    EXPECT_EQ(tally.eoss, 1) << "the answer queued was not written first";
    EXPECT_EQ(tally.disconnected, 1);
}

// ---- the end of a drain, for a class that declares no on(event::eos&&) ---------------------------------------------
// The write that drains the queue of such a class tells nobody: the dispatch itself watches readability alone again,
// after its last handler, and takes the loop's kill for what it is when the loop stopped the watcher under it. Two
// classes, one for each way the dispatch is compiled: no notification handler at all, and `on(event::pending_write&&)`
// alone, of a class its handlers may destroy.

using NoNotification = TextClient<false, 0u>;
static_assert(!qb::has_on<NoNotification, qb::io::async::event::eos> && !qb::has_on<NoNotification, qb::io::async::event::pending_write>
                  && !io_detail::destructible_object<NoNotification>,
              "a class that declares no notification handler, and is not destructible in its handlers");
static_assert(!qb::has_on<OnlyPendingWrite, qb::io::async::event::eos> && io_detail::destructible_object<OnlyPendingWrite>,
              "a destructible class that declares on(event::pending_write&&) declares no on(event::eos&&)");

class DrainWithNoEosHandler : public DestroyedInHandler {
protected:
    std::string received; ///< what the peer read

    /// What the peer's socket holds now, read without waiting.
    [[nodiscard]] std::string const &
    read_by_the_peer() {
        char buffer[64];
        for (int n = peer.sock.read(buffer, sizeof(buffer)); n > 0; n = peer.sock.read(buffer, sizeof(buffer)))
            received.append(buffer, static_cast<std::size_t>(n));
        return received;
    }

    /// A client whose first message suspended its reading, a second one retained in its buffer.
    template <typename Client>
    std::unique_ptr<Client>
    suspended_with_a_message_retained() {
        auto client                    = connected<Client>();
        client->hooks.pause_on_message = true;
        peer.send("one\ntwo\n");
        EXPECT_TRUE(run_until([&] { return tally.messages == 1; })) << "the first message never came";
        EXPECT_TRUE(client->reading_paused());
        EXPECT_EQ(client->buffered(), 4u) << "the case proves nothing: the suspension retained no second message";
        return client;
    }

    template <typename Client>
    void
    a_drained_write_watches_readability_alone() {
        auto client = connected<Client>();
        ASSERT_EQ(client->watched(), EV_READ);
        *client << "out\n"; // queued, and writability watched for it
        ASSERT_EQ(client->watched(), EV_READ | EV_WRITE) << "the case proves nothing: no writability was watched for the queued output";
        ASSERT_TRUE(run_until([&] { return read_by_the_peer() == "out\n"; })) << "the queued output never reached the peer";
        EXPECT_EQ(client->queued(), 0u);
        EXPECT_TRUE(client->watching());
        EXPECT_EQ(client->watched(), EV_READ) << "writability was still watched after the write that drained the queue";
        peer.send("in\n"); // and it reads on
        ASSERT_TRUE(run_until([&] { return tally.messages == 1; })) << "the object no longer read";
        EXPECT_EQ(client->watched(), EV_READ);
        EXPECT_EQ(tally.disconnected, 0);
    }

    template <typename Client>
    void
    a_dispatch_its_loop_killed_ends_it_after_the_write_that_drained() {
        auto client = connected<Client>();
        *client << "out\n";               // queued: the killed dispatch writes it, the socket takes it, the queue is empty
        client->killed_as_fd_kill_does(); // the watcher stopped, an error fed with a readability and a writability
        ASSERT_TRUE(run_until([&] { return tally.disposed == 1; }))
            << "the loop's kill never ended an object with no on(event::eos&&) whose write drained its queue";
        EXPECT_EQ(tally.disconnected, 1);
        EXPECT_TRUE(run_until([&] { return read_by_the_peer() == "out\n"; })) << "the output queued was not written first";
        EXPECT_EQ(tally.pending_writes, 0) << "a queue the write drained was told as left";
    }
};

TEST_F(DrainWithNoEosHandler, ADrainedWriteWatchesReadabilityAlone) {
    a_drained_write_watches_readability_alone<NoNotification>();
}

TEST_F(DrainWithNoEosHandler, ADrainedWriteOfADestructibleClassWatchesReadabilityAlone) {
    a_drained_write_watches_readability_alone<OnlyPendingWrite>();
}

TEST_F(DrainWithNoEosHandler, ADispatchItsLoopKilledEndsItAfterTheWriteThatDrained) {
    a_dispatch_its_loop_killed_ends_it_after_the_write_that_drained<NoNotification>();
}

TEST_F(DrainWithNoEosHandler, ADispatchItsLoopKilledEndsADestructibleClassAfterTheWriteThatDrained) {
    a_dispatch_its_loop_killed_ends_it_after_the_write_that_drained<OnlyPendingWrite>();
}

// A resume from outside every dispatch owes the slice of what the suspension retained to a dispatch asked of the
// loop: that dispatch slices, then writes what is queued, and the end of its drain is the same one.
TEST_F(DrainWithNoEosHandler, ADrainedWriteOfTheDispatchThatSlicesWhatASuspensionRetainedWatchesReadabilityAlone) {
    auto client = suspended_with_a_message_retained<NoNotification>();
    ASSERT_FALSE(HasFailure());
    *client << "out\n";
    ASSERT_EQ(client->watched() & EV_WRITE, EV_WRITE) << "the case proves nothing: no writability was watched for the queued output";
    client->resume_reading(); // the slice is owed from here
    ASSERT_TRUE(run_until([&] { return tally.messages == 2; })) << "the retained message never came";
    ASSERT_TRUE(run_until([&] { return read_by_the_peer() == "out\n"; })) << "the queued output never reached the peer";
    EXPECT_EQ(client->queued(), 0u);
    EXPECT_TRUE(client->watching());
    EXPECT_EQ(client->watched(), EV_READ) << "writability was still watched after the write that drained the queue";
    EXPECT_EQ(tally.disconnected, 0);
}

TEST_F(DrainWithNoEosHandler, ADispatchItsLoopKilledWithASliceOwedSlicesWritesAndEndsIt) {
    auto client = suspended_with_a_message_retained<NoNotification>();
    ASSERT_FALSE(HasFailure());
    *client << "out\n";
    client->resume_reading();         // the slice is owed from here
    client->killed_as_fd_kill_does(); // stops the watcher -- what the resume asked of the loop is dropped --, then the kill
    ASSERT_TRUE(run_until([&] { return tally.disposed == 1; }))
        << "the loop's kill never ended an object with no on(event::eos&&) whose write drained its queue";
    EXPECT_EQ(tally.messages, 2) << "the message the suspension retained was not sliced first";
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_TRUE(run_until([&] { return read_by_the_peer() == "out\n"; })) << "the output queued was not written first";
}

// ---- the frames themselves: every handler runs under one, and none stays in the object --------------------------------

TEST_F(DestroyedInHandler, EveryHandlerRunsUnderAFrameAndNoneStaysInTheObject) {
    auto          client   = connected<Doomed>();
    Doomed *const raw      = client.get();
    int           handlers = 0, unframed = 0;
    const Hook    counted = [&, raw] {
        ++handlers;
        if (!framed(*raw))
            ++unframed;
    };
    client->hooks.message = client->hooks.pending_read = client->hooks.eof = client->hooks.eos = counted;
    client->hooks.pending_write = client->hooks.disconnected = client->hooks.dispose = client->hooks.timer = counted;
    EXPECT_FALSE(framed(*raw)) << "a frame before any dispatch";
    peer.send("one\npart");
    ASSERT_TRUE(run_until([&] { return tally.pending_reads == 1; })) << "the pending read never came";
    EXPECT_FALSE(framed(*raw)) << "the read's dispatch left its frame in the object";
    peer.send("-two\n");
    ASSERT_TRUE(run_until([&] { return tally.eofs == 1; })) << "the eof never came";
    *client << "out\n";
    ASSERT_TRUE(run_until([&] { return tally.eoss == 1; })) << "the eos never came";
    EXPECT_FALSE(framed(*raw)) << "the write's dispatch left its frame in the object";
    client->setTimeout(10ms);
    ASSERT_TRUE(run_until([&] { return tally.timers == 1; })) << "the timer never fired";
    EXPECT_FALSE(framed(*raw)) << "the timer's dispatch left its frame in the object";
    EXPECT_TRUE(client->a_frame_of_its_own_saw_nothing());
    EXPECT_FALSE(framed(*raw)) << "a frame of its own function stayed in the object";
    client->transport().write_cap = 4096;
    client->publish(std::string(std::size_t{64} << 10, 'x'));
    ASSERT_TRUE(run_until([&] { return tally.pending_writes >= 1; })) << "the pending write never came";
    EXPECT_FALSE(framed(*raw)) << "the write's dispatch left its frame in the object";
    client->end_now(); // dispose() as the outermost frame: on(disconnected), on(dispose)
    EXPECT_FALSE(framed(*raw)) << "dispose() left its frame in the object";
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 1);
    EXPECT_EQ(handlers, tally.messages + tally.pending_reads + tally.eofs + tally.eoss + tally.pending_writes + tally.timers + 2);
    EXPECT_GE(handlers, 9);
    EXPECT_EQ(unframed, 0) << "a handler ran under no frame of its object";
}

// A frame of its own function, under the dispatch's, ends before the destruction: the dispatch's frame is the
// object's again, and sees it.
TEST_F(DestroyedInHandler, InOnMessageAfterAFrameOfItsOwnFunctionEnded) {
    auto          client       = connected<Doomed>();
    Doomed *const raw          = client.get();
    bool          saw_nothing  = false;
    bool          still_framed = false;
    client->hooks.message      = [&, raw] {
        saw_nothing  = raw->a_frame_of_its_own_saw_nothing();
        still_framed = framed(*raw);
        client.reset();
    };
    peer.send("first\nsecond\n");
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the message never came";
    settle();
    EXPECT_TRUE(saw_nothing);
    EXPECT_TRUE(still_framed) << "the end of an inner frame took the dispatch's frame out of the object";
    EXPECT_EQ(tally.messages, 1) << "the second message was handed to a destroyed object";
}

// ---- a class derived from one that opted in: what the refusal of an opt-in on the derived class says to write --------

TEST_F(DestroyedInHandler, AClassDerivedFromOneThatOptedInInOnMessageWithASecondMessageInTheSameRead) {
    auto client           = connected<FurtherDerived>();
    client->hooks.message = [&] {
        client.reset();
    };
    peer.send("first\nsecond\n"); // one write: both in one read
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the message never came";
    settle();
    EXPECT_EQ(tally.messages, 1) << "the second message was handed to a destroyed object";
    EXPECT_EQ(tally.disconnected, 0);
    EXPECT_EQ(tally.disposed, 0);
}

TEST_F(DestroyedInHandler, AClassDerivedFromOneThatOptedInInOnDisconnectedOfADisconnectNowFromOutsideEveryDispatch) {
    auto client                = connected<FurtherDerived>();
    client->hooks.disconnected = [&] {
        client.reset();
    };
    settle();
    client.get()->end_now(); // no frame of the object on the stack: dispose() makes the only one
    EXPECT_EQ(client, nullptr);
    settle();
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 0) << "on(dispose) ran on a destroyed object";
}

// ---- the base written virtual ------------------------------------------------------------------------------------------

TEST_F(DestroyedInHandler, TheBaseWrittenVirtualInOnMessageWithASecondMessageInTheSameRead) {
    auto client           = connected<VirtualBase>();
    client->hooks.message = [&] {
        client.reset();
    };
    peer.send("first\nsecond\n"); // one write: both in one read
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the message never came";
    settle();
    EXPECT_EQ(tally.messages, 1) << "the second message was handed to a destroyed object";
    EXPECT_EQ(tally.disconnected, 0);
    EXPECT_EQ(tally.disposed, 0);
}

// ---- a protocol's destructor: the protocols a dispatch retired, ended once it returns ----------------------------------
// A handler that clears its protocols under the dispatch retires them (Huly QB-1278); the dispatch ends them as it
// returns, one destructor after the other, and reads its protocol list and the object after each. A destructor that
// destroys the object -- or runs the loop in which one of its handlers does -- left that read on freed memory.

TEST_F(DestroyedInHandler, InItsTimerInALoopRunFromTheDestructorOfAProtocolItsDispatchRetired) {
    auto client           = connected<Retiring>();
    client->hooks.message = [&] {
        client->setTimeout(30ms);  // armed here: a timer armed before the message is sent may fire before it is read
        client->clear_protocols(); // under the dispatch: retired, ended once the read pass returns
    };
    bool in_the_destructor = false, fired_there = false;
    client->hooks.timer = [&] {
        fired_there = in_the_destructor;
        client.reset(); // its own timer: a handler, fired in the loop the destructor runs
    };
    protocol_destroyed = [&] {
        in_the_destructor = true;
        static_cast<void>(run_until([&] { return client == nullptr; }));
        in_the_destructor = false;
    };
    peer.send("x\n");
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "never destroyed";
    settle();
    EXPECT_EQ(tally.messages, 1);
    EXPECT_EQ(tally.timers, 1);
    EXPECT_TRUE(fired_there) << "the timer did not fire in the loop the destructor runs: the case proves nothing";
    EXPECT_EQ(tally.eofs, 0) << "a handler of the dispatch that destroyed it ran";
    EXPECT_EQ(tally.disconnected, 0);
    EXPECT_EQ(tally.disposed, 0);
}

TEST_F(DestroyedInHandler, InTheDestructorOfTheFirstOfTwoProtocolsItsDispatchRetired) {
    auto client = connected<Retiring>();
    client->switch_again(); // two protocols: the clear ends both, the first one's destructor destroys the object
    client->hooks.message = [&] {
        client->clear_protocols();
    };
    protocol_destroyed = [&] {
        client.reset();
    };
    peer.send("x\n");
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "never destroyed";
    settle();
    EXPECT_EQ(tally.messages, 1);
    EXPECT_EQ(tally.eofs, 0) << "a handler of the dispatch that destroyed it ran";
    EXPECT_EQ(tally.disconnected, 0);
    EXPECT_EQ(tally.disposed, 0);
}

// A handler that switches a new protocol in after the clear -- an upgrade -- leaves its read pass going on: the pass
// answers true, and only the end of the retired protocols says the object is gone.
TEST_F(DestroyedInHandler, InTheDestructorOfAProtocolItsDispatchRetiredForANewOne) {
    auto client           = connected<Retiring>();
    client->hooks.message = [&] {
        client->clear_protocols();
        client->switch_again(); // the new one is active: the read pass goes on with it
    };
    protocol_destroyed = [&] {
        client.reset();
    };
    peer.send("x\n");
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "never destroyed";
    settle();
    EXPECT_EQ(tally.messages, 1);
    EXPECT_EQ(tally.eofs, 0) << "a handler of the dispatch that destroyed it ran";
    EXPECT_EQ(tally.disconnected, 0);
    EXPECT_EQ(tally.disposed, 0);
}

TEST_F(DestroyedInHandler, InTheDestructorOfAProtocolTheHandlerOfASliceRetiredForANewOne) {
    auto client                    = connected<Retiring>();
    client->hooks.pause_on_message = true;
    peer.send("one\ntwo\n");
    ASSERT_TRUE(run_until([&] { return tally.messages == 1; })) << "the first message never came";
    settle();
    ASSERT_EQ(tally.messages, 1) << "the case proves nothing: the suspension did not retain the second message";
    client->hooks.message = [&] {
        client->clear_protocols();
        client->switch_again();
    };
    protocol_destroyed = [&] {
        client.reset();
    };
    client->resume_reading();
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "never destroyed";
    settle();
    EXPECT_EQ(tally.messages, 2);
    EXPECT_EQ(tally.eofs, 0) << "a handler of the dispatch that destroyed it ran";
    EXPECT_EQ(tally.disconnected, 0);
}

TEST_F(DestroyedInHandler, InTheDestructorOfAProtocolTheHandlerOfASliceRetired) {
    auto client                    = connected<Retiring>();
    client->hooks.pause_on_message = true; // the first message suspends the reading: the second stays in the buffer
    peer.send("one\ntwo\n");
    ASSERT_TRUE(run_until([&] { return tally.messages == 1; })) << "the first message never came";
    settle();
    ASSERT_EQ(tally.messages, 1) << "the case proves nothing: the suspension did not retain the second message";
    client->hooks.message = [&] {
        client->clear_protocols(); // under the slice's dispatch: retired, ended once its pass returns
    };
    protocol_destroyed = [&] {
        client.reset();
    };
    client->resume_reading(); // the retained message is sliced from the loop, by a dispatch of its own
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "never destroyed";
    settle();
    EXPECT_EQ(tally.messages, 2);
    EXPECT_EQ(tally.eofs, 0) << "a handler of the dispatch that destroyed it ran";
    EXPECT_EQ(tally.disconnected, 0);
}

// ---- a protocol's destructor outside every dispatch: a clear, a reconnect's reset ------------------------------------

TEST_F(DestroyedInHandler, InTheDestructorOfAProtocolItsClearOutsideEveryDispatchEnds) {
    auto client = connected<Retiring>();
    settle();
    protocol_destroyed = [&] {
        client.reset();
    };
    client->clear_protocols(); // no dispatch, no pass: its protocol ends before it returns
    EXPECT_EQ(client, nullptr);
    settle();
    EXPECT_EQ(tally.disconnected, 0);
    EXPECT_EQ(tally.disposed, 0);
}

TEST_F(DestroyedInHandler, InTheDestructorOfAProtocolItsResetForReconnectEnds) {
    auto client = connected<Retiring>();
    settle();
    protocol_destroyed = [&] {
        client.reset();
    };
    client->reset_to_reconnect(); // its clear ends its protocol, and the reset goes on only past the mark
    EXPECT_EQ(client, nullptr);
    settle();
    EXPECT_EQ(tally.disconnected, 0);
}

// ---- a pass: the call it is held across, and the protocols its end ends ------------------------------------------------

#if !defined(NDEBUG) && !defined(_WIN32)
// A pass kept when its enclosing frame ends loses its place in the chain. Check the diagnostic while the client
// is still alive. No destruction of the client under the pass is needed to tell the two cases apart.
TEST_F(DestroyedInHandler, APassKeptPastItsEnclosingFrameStopsWhereThatFrameEnds) {
    auto client = connected<Retiring>();
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    EXPECT_DEATH(static_cast<void>(client->pass_past_its_frame()), "outlived its enclosing frame");
}
#endif

TEST_F(DestroyedInHandler, InOnDisconnectedOfADisconnectNowAPassIsHeldAcross) {
    auto client                = connected<Retiring>();
    client->hooks.disconnected = [&] {
        client.reset();
    };
    settle();
    client->disconnect_now_under_a_pass(); // the pass ends after the object is gone: it reads nothing of it
    EXPECT_EQ(client, nullptr);
    settle();
    EXPECT_EQ(tally.disconnected, 1);
    EXPECT_EQ(tally.disposed, 0) << "on(dispose) ran on a destroyed object";
}

TEST_F(DestroyedInHandler, InTheDestructorOfAProtocolTheEndOfAPassEnds) {
    auto client = connected<Retiring>();
    settle();
    protocol_destroyed = [&] {
        client.reset();
    };
    client->clear_under_a_pass(); // retired under the pass, ended as it ends
    EXPECT_EQ(client, nullptr);
    settle();
    EXPECT_EQ(tally.disconnected, 0);
}

// What a pass ends, it ends under a frame of the object, and leaves none in it: and a clear made once it has ended ends
// its protocols at once, as any clear outside every pass does.
TEST_F(DestroyedInHandler, NotDestroyedAPassEndsItsClearUnderAFrameAndALaterClearEndsAtOnce) {
    auto            client = connected<Retiring>();
    Retiring *const raw    = client.get();
    settle();
    int  ended         = 0;
    bool under         = false;
    protocol_destroyed = [&, raw] {
        ++ended;
        under = framed(*raw);
    };
    EXPECT_TRUE(raw->a_pass_ended_its_clear_and_left_no_frame(ended)) << "the clear under the pass was not held by it";
    EXPECT_TRUE(under) << "the end of a pass ran a protocol's destructor under no frame of the object";
    client->switch_again();
    protocol_destroyed = [&] {
        ++ended;
    };
    client->clear_protocols(); // outside every pass: at once
    EXPECT_EQ(ended, 2) << "a clear made after a pass ended was still held";
    EXPECT_FALSE(framed(*raw));
    client.reset();
    settle();
}

// ---- a datagram object: its read pass reads its input after the handlers, its timer goes on after a throw ------------

/// A datagram object over UDP -- `Base`: `udp::server` or `udp::client` --, with an inactivity timer (disarmed until a
/// case arms it), derived from `destructible_in_handlers<itself>`.
template <template <typename> class Base>
class DoomedDatagrams
    : public Base<DoomedDatagrams<Base>>
    , public qb::io::async::with_timeout<DoomedDatagrams<Base>>
    , public qb::io::async::destructible_in_handlers<DoomedDatagrams<Base>> {
public:
    using Protocol = qb::protocol::text::command<DoomedDatagrams>;

    Tally *tally = nullptr;
    Hooks  hooks;
    bool   answers = false;         ///< each message is answered to its sender: output queued, written by the dispatch that read
    int    in = 0, pendingRead = 0; ///< An application's own names: the input whose incomplete tail is dropped is the transport's.
    int    transport = 0;           ///< ... and so is the socket a disconnection is told about.

    DoomedDatagrams()
        : qb::io::async::with_timeout<DoomedDatagrams>(qb::duration::zero()) {}

    void
    on(typename Protocol::message &&message) {
        tally->texts.emplace_back(message.text);
        if (answers)
            *this << "answer\n";
        call(tally->messages, hooks.message, hooks.throw_after_message);
    }
    void
    on(qb::io::async::event::pending_read &&) {
        call(tally->pending_reads, hooks.pending_read, hooks.throw_after_pending_read);
    }
    void
    on(qb::io::async::event::eof &&) {
        call(tally->eofs, hooks.eof, hooks.throw_after_eof);
    }
    void
    on(qb::io::async::event::eos &&) {
        call(tally->eoss, hooks.eos, hooks.throw_after_eos);
    }
    void
    on(qb::io::async::event::pending_write &&) {
        call(tally->pending_writes, hooks.pending_write, hooks.throw_after_pending_write);
    }
    void
    on(qb::io::async::event::disconnected &&) {
        call(tally->disconnected, hooks.disconnected, hooks.throw_after_disconnected);
    }
    void
    on(qb::io::async::event::dispose &&) {
        call(tally->disposed, hooks.dispose, hooks.throw_after_dispose);
    }
    void
    on(qb::io::async::event::timer &) {
        call(tally->timers, hooks.timer, hooks.throw_after_timer);
    }

    /// `disconnect_now()` with no frame of this class's own: `dispose()` is the outermost frame of the object.
    void
    end_now() {
        this->disconnect_now();
    }
};

using UdpServer = DoomedDatagrams<qb::io::async::udp::server>;
using UdpClient = DoomedDatagrams<qb::io::async::udp::client>;

static_assert(io_detail::opt_in_of<UdpServer>() == io_detail::opt_in::honoured
                  && io_detail::opt_in_of<UdpClient>() == io_detail::opt_in::honoured,
              "a datagram object named to udp::server<T> or udp::client<T>: honoured");

template <typename Object>
class DestroyedInADatagramHandler : public ::testing::Test {
protected:
    Tally                   tally;
    std::unique_ptr<Object> object;
    qb::io::udp::socket     peer;
    qb::io::endpoint        to;

    void
    SetUp() override {
        qb::io::async::init();
        object        = std::make_unique<Object>();
        object->tally = &tally;
        auto &socket  = static_cast<qb::io::transport::udp &>(*object).transport();
        ASSERT_EQ(socket.bind_v4(0, "127.0.0.1"), 0);
        to = qb::io::endpoint().as_in("127.0.0.1", socket.local_endpoint().port());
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

    /// One datagram of more requests than a write pass writes answers (`datagrams_a_pass`, Huly QB-1284): the write
    /// half of the dispatch that read it leaves the last answer queued, and `on(event::pending_write)` is handed. Two
    /// requests did when a pass wrote one datagram.
    void
    send_more_than_a_pass_answers() {
        std::string requests;
        for (int request = 0; request <= qb::io::async::detail::datagrams_a_pass; ++request)
            requests += "one\n";
        send(requests);
    }
};

struct DatagramObjectName {
    template <typename Object>
    static std::string
    GetName(int) {
        return std::is_same_v<Object, UdpServer> ? "UdpServer" : "UdpClient";
    }
};
using DatagramObjects = ::testing::Types<UdpServer, UdpClient>;
TYPED_TEST_SUITE(DestroyedInADatagramHandler, DatagramObjects, DatagramObjectName);

TYPED_TEST(DestroyedInADatagramHandler, InOnMessage) {
    this->object->hooks.message = [&] {
        this->object.reset();
    };
    this->send("one\ntwo\n");
    ASSERT_TRUE(run_until([&] { return this->object == nullptr; })) << "the datagram never came";
    settle();
    EXPECT_EQ(this->tally.messages, 1) << "the second message was handed to a destroyed object";
}

TYPED_TEST(DestroyedInADatagramHandler, InOnMessageThatThenThrows) {
    this->object->hooks.message = [&] {
        this->object.reset();
    };
    this->object->hooks.throw_after_message = true;
    this->send("one\ntwo\n");
    ASSERT_TRUE(run_until([&] { return this->object == nullptr; })) << "the datagram never came";
    settle();
    EXPECT_EQ(this->tally.messages, 1);
}

TYPED_TEST(DestroyedInADatagramHandler, InOnMessageItAnswered) {
    this->object->answers       = true;
    this->object->hooks.message = [&] {
        this->object.reset();
    };
    this->send("one\ntwo\n");
    ASSERT_TRUE(run_until([&] { return this->object == nullptr; })) << "the datagram never came";
    settle();
    EXPECT_EQ(this->tally.messages, 1) << "the second message was handed to a destroyed object";
    EXPECT_EQ(this->tally.eoss, 0) << "the write half of the dispatch ran for a destroyed object";
}

TYPED_TEST(DestroyedInADatagramHandler, InOnEofOfItsDatagram) {
    this->object->hooks.eof = [&] {
        this->object.reset();
    };
    this->send("one\n");
    ASSERT_TRUE(run_until([&] { return this->object == nullptr; })) << "the eof never came";
    settle();
    EXPECT_EQ(this->tally.messages, 1);
    EXPECT_EQ(this->tally.eofs, 1);
}

TYPED_TEST(DestroyedInADatagramHandler, InOnEofThatThenThrows) {
    this->object->hooks.eof = [&] {
        this->object.reset();
    };
    this->object->hooks.throw_after_eof = true;
    this->send("one\n");
    ASSERT_TRUE(run_until([&] { return this->object == nullptr; })) << "the eof never came";
    settle();
    EXPECT_EQ(this->tally.eofs, 1);
}

TYPED_TEST(DestroyedInADatagramHandler, InOnPendingReadOfAnIncompleteFrame) {
    this->object->hooks.pending_read = [&] {
        this->object.reset();
    };
    this->send("one\npart");
    ASSERT_TRUE(run_until([&] { return this->object == nullptr; })) << "the pending read never came";
    settle();
    EXPECT_EQ(this->tally.messages, 1);
    EXPECT_EQ(this->tally.pending_reads, 1);
}

TYPED_TEST(DestroyedInADatagramHandler, InOnPendingReadThatThenThrows) {
    this->object->hooks.pending_read = [&] {
        this->object.reset();
    };
    this->object->hooks.throw_after_pending_read = true;
    this->send("one\npart");
    ASSERT_TRUE(run_until([&] { return this->object == nullptr; })) << "the pending read never came";
    settle();
    EXPECT_EQ(this->tally.pending_reads, 1);
}

TYPED_TEST(DestroyedInADatagramHandler, InOnEosOfItsAnswer) {
    this->object->answers   = true;
    this->object->hooks.eos = [&] {
        this->object.reset();
    };
    this->send("one\n");
    ASSERT_TRUE(run_until([&] { return this->object == nullptr; })) << "the eos never came";
    settle();
    EXPECT_EQ(this->tally.eoss, 1);
}

TYPED_TEST(DestroyedInADatagramHandler, InOnEosThatThenThrows) {
    this->object->answers   = true;
    this->object->hooks.eos = [&] {
        this->object.reset();
    };
    this->object->hooks.throw_after_eos = true;
    this->send("one\n");
    ASSERT_TRUE(run_until([&] { return this->object == nullptr; })) << "the eos never came";
    settle();
    EXPECT_EQ(this->tally.eoss, 1);
}

TYPED_TEST(DestroyedInADatagramHandler, InOnPendingWriteOfAPassThatLeftAnAnswerQueued) {
    this->object->answers             = true;
    this->object->hooks.pending_write = [&] {
        this->object.reset();
    };
    this->send_more_than_a_pass_answers(); // the pass writes its budget of answers and leaves the last
    ASSERT_TRUE(run_until([&] { return this->object == nullptr; })) << "the pending write never came";
    settle();
    EXPECT_EQ(this->tally.pending_writes, 1);
    EXPECT_EQ(this->tally.eoss, 0);
}

TYPED_TEST(DestroyedInADatagramHandler, InOnPendingWriteThatThenThrows) {
    this->object->answers             = true;
    this->object->hooks.pending_write = [&] {
        this->object.reset();
    };
    this->object->hooks.throw_after_pending_write = true;
    this->send_more_than_a_pass_answers();
    ASSERT_TRUE(run_until([&] { return this->object == nullptr; })) << "the pending write never came";
    settle();
    EXPECT_EQ(this->tally.pending_writes, 1);
}

TYPED_TEST(DestroyedInADatagramHandler, InOnDisconnectedItsOwnDisconnectDelivers) {
    this->object->hooks.disconnected = [&] {
        this->object.reset();
    };
    settle();
    this->object->disconnect();
    ASSERT_TRUE(run_until([&] { return this->object == nullptr; })) << "the disconnection never came";
    settle();
    EXPECT_EQ(this->tally.disconnected, 1);
    EXPECT_EQ(this->tally.disposed, 0) << "on(dispose) ran on a destroyed object";
}

TYPED_TEST(DestroyedInADatagramHandler, InOnDisposeItsOwnDisconnectLeadsTo) {
    this->object->hooks.dispose = [&] {
        this->object.reset();
    };
    settle();
    this->object->disconnect();
    ASSERT_TRUE(run_until([&] { return this->object == nullptr; })) << "the disposal never came";
    settle();
    EXPECT_EQ(this->tally.disconnected, 1);
    EXPECT_EQ(this->tally.disposed, 1);
}

TYPED_TEST(DestroyedInADatagramHandler, InOnDisconnectedOfADisconnectNowFromOutsideEveryDispatch) {
    this->object->hooks.disconnected = [&] {
        this->object.reset();
    };
    settle();
    this->object.get()->end_now();
    EXPECT_EQ(this->object, nullptr);
    settle();
    EXPECT_EQ(this->tally.disconnected, 1);
    EXPECT_EQ(this->tally.disposed, 0) << "on(dispose) ran on a destroyed object";
}

TYPED_TEST(DestroyedInADatagramHandler, InItsTimer) {
    this->object->hooks.timer = [&] {
        this->object.reset();
    };
    this->object->setTimeout(20ms);
    ASSERT_TRUE(run_until([&] { return this->object == nullptr; })) << "the timer never fired";
    settle();
    EXPECT_EQ(this->tally.timers, 1);
}

TYPED_TEST(DestroyedInADatagramHandler, InItsTimerThatThenThrows) {
    this->object->hooks.timer = [&] {
        this->object.reset();
    };
    this->object->hooks.throw_after_timer = true;
    this->object->setTimeout(20ms);
    ASSERT_TRUE(run_until([&] { return this->object == nullptr; })) << "the timer never fired";
    settle();
    EXPECT_EQ(this->tally.timers, 1);
}

TYPED_TEST(DestroyedInADatagramHandler, InItsTimerOfALoopRunItsMessageMakesThatThenThrows) {
    auto *const raw           = this->object.get();
    this->object->hooks.timer = [&] {
        this->object.reset();
    };
    this->object->hooks.throw_after_message = true;
    this->object->hooks.message             = [&, raw] {
        raw->setTimeout(10ms);
        ASSERT_TRUE(run_until([&] { return this->object == nullptr; })) << "the nested timer never fired";
    };
    this->send("one\ntwo\n");
    ASSERT_TRUE(run_until([&] { return this->object == nullptr; })) << "the datagram never came";
    settle();
    EXPECT_EQ(this->tally.messages, 1) << "the second message was handed to a destroyed object";
    EXPECT_EQ(this->tally.timers, 1);
}

// ---- a datagram object derived from it that is NOT destroyed: what any datagram object does ---------------------------

// The incomplete frame a datagram ended with is dropped once its `pending_read` has been told -- for an object derived
// from it, by the dispatch after it has read its frame's mark: kept, it became the head of the next datagram's frame.
TYPED_TEST(DestroyedInADatagramHandler, NotDestroyedTheIncompleteTailOfADatagramIsDropped) {
    this->send("one\npart");
    ASSERT_TRUE(run_until([&] { return this->tally.pending_reads == 1; })) << "the pending read never came";
    this->send("two\n");
    ASSERT_TRUE(run_until([&] { return this->tally.messages == 2; })) << "the second datagram never came";
    settle();
    ASSERT_EQ(this->tally.texts.size(), 2u);
    EXPECT_EQ(this->tally.texts[1], "two") << "the incomplete tail of a datagram became the head of the next one";
    EXPECT_FALSE(framed(*this->object)) << "a dispatch left its frame in the object";
}

TYPED_TEST(DestroyedInADatagramHandler, NotDestroyedItsTimerThatThrowsIsArmedAgain) {
    this->object->hooks.throw_after_timer = true;
    this->object->setTimeout(20ms);
    ASSERT_TRUE(run_until([&] { return this->tally.timers >= 2; })) << "the timer of an object that goes on was not armed again";
    this->object->setTimeout(qb::duration::zero());
    EXPECT_FALSE(framed(*this->object)) << "the timer's dispatch left its frame in the object";
}

#ifdef QB_WITH_LOGGING
// ---- what the log says of a datagram object's handler that destroyed its object, then threw --------------------------
// A datagram object goes on after a handler's exception, and the log says so -- of a living one. Of one its handler
// destroyed first, the line said the same: the object named as going on no longer existed.

/// The line logged for `handler` of a destroyed object, and no line that says an object goes on.
inline void
expect_logged_as_destroyed(std::string const &logged, std::string const &handler) {
    EXPECT_NE(logged.find(handler + " threw: a handler threw after its hook -- contained, its object was destroyed by it"), std::string::npos)
        << "the throw of a handler that destroyed its object was not logged as that:\n"
        << logged;
    EXPECT_EQ(logged.find("the object goes on"), std::string::npos) << "a destroyed object was logged as going on:\n" << logged;
}

TYPED_TEST(DestroyedInADatagramHandler, InOnEofThatThenThrowsIsLoggedAsDestroyed) {
    qb::io::test::own_log log;
    this->object->hooks.eof = [&] {
        this->object.reset();
    };
    this->object->hooks.throw_after_eof = true;
    this->send("one\n");
    ASSERT_TRUE(run_until([&] { return this->object == nullptr; })) << "the eof never came";
    settle();
    expect_logged_as_destroyed(log.drained(), "on(event::eof)");
}

TYPED_TEST(DestroyedInADatagramHandler, InOnPendingReadThatThenThrowsIsLoggedAsDestroyed) {
    qb::io::test::own_log log;
    this->object->hooks.pending_read = [&] {
        this->object.reset();
    };
    this->object->hooks.throw_after_pending_read = true;
    this->send("one\npart");
    ASSERT_TRUE(run_until([&] { return this->object == nullptr; })) << "the pending read never came";
    settle();
    expect_logged_as_destroyed(log.drained(), "on(event::pending_read)");
}

TYPED_TEST(DestroyedInADatagramHandler, InOnEosThatThenThrowsIsLoggedAsDestroyed) {
    qb::io::test::own_log log;
    this->object->answers   = true;
    this->object->hooks.eos = [&] {
        this->object.reset();
    };
    this->object->hooks.throw_after_eos = true;
    this->send("one\n");
    ASSERT_TRUE(run_until([&] { return this->object == nullptr; })) << "the eos never came";
    settle();
    expect_logged_as_destroyed(log.drained(), "on(event::eos)");
}

TYPED_TEST(DestroyedInADatagramHandler, InOnPendingWriteThatThenThrowsIsLoggedAsDestroyed) {
    qb::io::test::own_log log;
    this->object->answers             = true;
    this->object->hooks.pending_write = [&] {
        this->object.reset();
    };
    this->object->hooks.throw_after_pending_write = true;
    this->send_more_than_a_pass_answers();
    ASSERT_TRUE(run_until([&] { return this->object == nullptr; })) << "the pending write never came";
    settle();
    expect_logged_as_destroyed(log.drained(), "on(event::pending_write)");
}

TYPED_TEST(DestroyedInADatagramHandler, NotDestroyedItsEofThatThrowsIsLoggedAsGoingOn) {
    qb::io::test::own_log log;
    this->object->hooks.throw_after_eof = true;
    this->send("one\n");
    ASSERT_TRUE(run_until([&] { return this->tally.eofs == 1; })) << "the eof never came";
    settle();
    const std::string logged = log.drained();
    EXPECT_NE(logged.find("on(event::eof) threw: a handler threw after its hook -- contained, the object goes on"), std::string::npos)
        << logged;
    EXPECT_EQ(logged.find("was destroyed"), std::string::npos) << "a living object was logged as destroyed:\n" << logged;
    this->send("two\n"); // and it does go on
    EXPECT_TRUE(run_until([&] { return this->tally.messages == 2; })) << "the object that goes on is deaf";
}

// ---- what the log says of a teardown hook that destroyed its object, then threw -------------------------------------
// One fact, one line, whatever the handler: a teardown hook -- on(event::disconnected&&), on(event::dispose&&) -- that
// destroyed its object, then threw, was logged "contained, the teardown completes", of a teardown that did not.

TEST_F(DestroyedInHandler, InOnDisconnectedThatThenThrowsIsLoggedAsDestroyed) {
    qb::io::test::own_log log;
    auto                  client = connected<Doomed>();
    client->hooks.disconnected   = [&] {
        client.reset();
    };
    client->hooks.throw_after_disconnected = true;
    settle();
    peer.sock.close();
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the disconnection never came";
    settle();
    EXPECT_EQ(tally.disposed, 0) << "on(dispose) ran on a destroyed object";
    const std::string logged = log.drained();
    expect_logged_as_destroyed(logged, "on(event::disconnected)");
    EXPECT_EQ(logged.find("the teardown completes"), std::string::npos) << "a teardown that did not complete was said to:\n" << logged;
}

TEST_F(DestroyedInHandler, InOnDisposeThatThenThrowsIsLoggedAsDestroyed) {
    qb::io::test::own_log log;
    auto                  client = connected<Doomed>();
    client->hooks.dispose        = [&] {
        client.reset();
    };
    client->hooks.throw_after_dispose = true;
    settle();
    peer.sock.close();
    ASSERT_TRUE(run_until([&] { return client == nullptr; })) << "the disposal never came";
    settle();
    const std::string logged = log.drained();
    expect_logged_as_destroyed(logged, "on(event::dispose)");
    EXPECT_EQ(logged.find("the teardown completes"), std::string::npos) << logged;
}

TEST_F(DestroyedInHandler, NotDestroyedItsOnDisconnectedThatThrowsIsLoggedAsTheTeardownCompleting) {
    qb::io::test::own_log log;
    auto                  client           = connected<Doomed>();
    client->hooks.throw_after_disconnected = true;
    settle();
    peer.sock.close();
    ASSERT_TRUE(run_until([&] { return tally.disposed == 1; })) << "the teardown did not complete";
    const std::string logged = log.drained();
    EXPECT_NE(logged.find("on(event::disconnected) threw: a handler threw after its hook -- contained, the teardown completes"),
              std::string::npos)
        << logged;
    EXPECT_EQ(logged.find("was destroyed"), std::string::npos) << "a living object was logged as destroyed:\n" << logged;
    client.reset();
}
#endif // QB_WITH_LOGGING

} // namespace destroyed_in_handler_test
