/**
 * @file qb/tests/io/unit/quic/quic-close-alloc.cpp
 * @brief A QUIC registry's closes with the allocator refusing what they ask: they still hold no place in the table
 *        across the release of a session, and let go what is theirs (Huly QB-1284).
 *
 * A release runs the session's destructor, the program's code, which may take out or admit any session. A connection's
 * close in a table of few slots asks for no memory, but for the list of the sessions it has left that an admission from
 * such a destructor makes; in a large table it asks for an index and, past a number of ids held on the stack, for their
 * list. Without them it lets as many sessions go, found again in the table. clearSessions() asks for none: the table
 * leaves the registry before its sessions go.
 *
 * A registry of few slots keeps nothing but its table of sessions: an admission asks for the memory of the session and of
 * its place in the table, a session taken out and a connection's close for none.
 *
 * A registry destroyed with its sessions lets them go in its destructor's body, in its table's order, and allocates
 * nothing to do it: with every allocation refused, each session is destroyed once, in that order.
 *
 * Alone in its binary: it replaces the global allocation functions (tests/shared/qb_test_global_allocation.h, all twenty
 * forms) to make the Nth allocation of the calling thread fail, and is registered where a program can replace them, as
 * uri-alloc is. Skipped under MSVC's debug standard library, as uri-alloc is.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup IO
 */

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/async/quic/io_handler.h>
#include <qb/io/async/quic/server.h>
#include <qb/io/async/quic/endpoint.h>
#include <qb/io/protocol/text.h>

#define QB_TEST_GLOBAL_ALLOCATION_LIVE // live(): the octets the program holds
#include "qb_test_global_allocation.h" // the twenty global allocation forms, replaced: admit() below fails one
#include "qb_test_private_member.h"
#include "../../shared/quic_test_doubles.h"

// Registered only where a program can replace the forms (tests/io/unit/CMakeLists.txt, uri-alloc's gate): the header
// replaces them all there, and none where a sanitizer's runtime defines them strong.
static_assert(qb::test::global_allocation::replaced,
              "registered where the header replaces no form: tests/io/unit/CMakeLists.txt's gate of this binary and "
              "qb_test_global_allocation.h's disagree");

// The Nth allocation of the calling thread fails, while armed, whichever form makes it.
namespace quic_close_alloc_test::injection {

thread_local int         countdown = -1;    ///< -1: off; otherwise the allocations left before the one that fails.
thread_local bool        fired     = false; ///< Whether the armed allocation was reached, and failed.
thread_local bool        every     = false; ///< Every allocation fails, while set; `fired` says whether one was asked for.
thread_local std::size_t asked     = 0;     ///< The allocations asked for.

inline bool
fail_now() noexcept {
    ++asked;
    if (every) {
        fired = true;
        return true;
    }
    if (countdown < 0)
        return false;
    if (countdown-- == 0) {
        countdown = -1;
        fired     = true;
        return true;
    }
    return false;
}

} // namespace quic_close_alloc_test::injection

bool
qb::test::global_allocation::admit(std::size_t) noexcept {
    return !quic_close_alloc_test::injection::fail_now();
}

namespace quic_close_alloc_test {

struct Registry;

/// A session of qb's own base whose destruction runs what the case handed its registry, once.
struct Session : public qb::io::async::quic::client<Session, Registry> {
    using Base = qb::io::async::quic::client<Session, Registry>;
    using Base::Base;
    ~Session() noexcept;
};

struct Registry : public qb::io::async::quic::io_handler<Registry, Session> {
    std::function<void(Session &)> on_destroyed; ///< run by the first session destroyed after it is set, then cleared

    /// The sessions let go while what they read of the registry lives: a case that failed leaves some.
    ~Registry() {
        on_destroyed = nullptr;
        clearSessions();
    }
};

inline Session::~Session() noexcept {
    if (auto act = std::exchange(server().on_destroyed, nullptr))
        act(*this);
}

using key = qb::io::async::quic::stream_key;

/// The entry a walk of the table holds when it lets the first session of `connection_id` go: the key after it.
inline std::optional<key>
walked_after_first_of(Registry &registry, std::uint64_t connection_id) {
    bool first = false;
    for (auto const &[k, session] : registry.sessions()) {
        if (first)
            return k;
        first = k.connection_id == connection_id;
    }
    return std::nullopt;
}

/// MSVC's debug standard library allocates in operations the standard makes noexcept (uri-alloc says which): a failure
/// injected there terminates inside the library.
inline bool
debug_library() noexcept {
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL != 0
    return true;
#else
    return false;
#endif
}

} // namespace quic_close_alloc_test

namespace quic_close_alloc_count_test {

struct Registry;

/// A session type of one's own: the registry keeps nothing of one it lets go.
struct Session {
    std::uint64_t stream_id;
    explicit Session(std::uint64_t id) noexcept
        : stream_id(id) {}
    [[nodiscard]] std::uint64_t
    id() const noexcept {
        return stream_id;
    }
};
struct Registry : public qb::io::async::quic::io_handler<Registry, Session> {};

} // namespace quic_close_alloc_count_test

namespace quic_close_kept_test {
using endpoint      = qb::io::async::quic::endpoint;
using backend_event = qb::io::quic::backend_event;
struct kept_batch {
    using type = std::vector<backend_event> endpoint::*;
};
struct kept_from {
    using type = std::size_t endpoint::*;
};
struct event_drain_streak {
    using type = std::uint32_t endpoint::*;
};

struct Server : endpoint {
    using endpoint::endpoint;
    std::vector<std::uint64_t> connected;
    std::vector<std::uint64_t> closed;
    void
    dispatch(qb::io::async::quic::event::connected const &event) override {
        connected.push_back(event.connection_id);
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &event) override {
        closed.push_back(event.connection_id);
    }
};
} // namespace quic_close_kept_test
template struct qb::io::test::private_member_door<quic_close_kept_test::kept_batch, &qb::io::async::quic::endpoint::_batch>;
template struct qb::io::test::private_member_door<quic_close_kept_test::kept_from, &qb::io::async::quic::endpoint::_batch_at>;
template struct qb::io::test::private_member_door<quic_close_kept_test::event_drain_streak,
                                                  &qb::io::async::quic::endpoint::_event_drain_failures>;

TEST(QuicCloseAlloc, PersistentPeerRegistrationFailureDoesNotHideTheListenersClose) {
    namespace t = quic_close_kept_test;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    auto     *raw = new qb::io::test::FakeQuicBackend;
    t::Server server{std::unique_ptr<qb::io::quic::backend>{raw}};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.connected.reserve(2);
    server.closed.reserve(2);
    // What a drain whose listing of 7 failed left: the batch it kept, told from its first event, and its streak of
    // failed event drains.
    auto &kept = server.*qb::io::test::private_member<t::kept_batch>::pointer;
    kept.push_back({t::backend_event::kind::connected, 7, 0, 0, "h3", {}});
    server.*qb::io::test::private_member<t::kept_from>::pointer          = 0;
    server.*qb::io::test::private_member<t::event_drain_streak>::pointer = 1;
    raw->queued_events.push_back({t::backend_event::kind::connection_closed, 0, 0, 0, {}, {}});

    quic_close_alloc_test::injection::fired = false;
    quic_close_alloc_test::injection::every = true;
    bool threw                              = false;
    try {
        server.close();
    } catch (...) {
        threw = true;
    }
    quic_close_alloc_test::injection::every = false;
    EXPECT_TRUE(quic_close_alloc_test::injection::fired) << "the peer registration did not try to allocate";
    EXPECT_FALSE(threw) << "close() propagated a persistent peer-registration allocation failure";
    EXPECT_TRUE(server.connected.empty());
    EXPECT_EQ(server.closed, (std::vector<std::uint64_t>{0}));
}

/**
 * @test A retry of a kept batch that fails again still drains its packets, and keeps the batch
 * @brief A pass that tells is followed by one packet drain: what its handlers left the backend to write leaves once
 *        they have run. The pass that retries a kept batch is such a pass also when the listing fails again before any
 *        handler ran: the call drains its packets twice -- its own drain, then the pass's --, lets the failure go on,
 *        and the batch waits whole for the next drain, which tells it.
 */
TEST(QuicCloseAlloc, ARetryOfAKeptBatchThatFailsAgainStillDrainsItsPacketsAndKeepsTheBatch) {
    namespace t = quic_close_kept_test;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    auto     *raw = new qb::io::test::FakeQuicBackend;
    t::Server server{std::unique_ptr<qb::io::quic::backend>{raw}};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.connected.reserve(2);
    server.closed.reserve(2);
    auto &kept = server.*qb::io::test::private_member<t::kept_batch>::pointer;
    kept.push_back({t::backend_event::kind::connected, 7, 0, 0, "h3", {}});
    server.*qb::io::test::private_member<t::kept_from>::pointer          = 0;
    server.*qb::io::test::private_member<t::event_drain_streak>::pointer = 1;
    const int drains_before                                              = raw->drain_packets_calls;

    quic_close_alloc_test::injection::fired = false;
    quic_close_alloc_test::injection::every = true;
    bool refused                            = false;
    try {
        server.poll();
    } catch (std::bad_alloc const &) {
        refused = true;
    }
    quic_close_alloc_test::injection::every = false;
    EXPECT_TRUE(quic_close_alloc_test::injection::fired) << "the peer registration did not try to allocate";
    EXPECT_TRUE(refused) << "the listing's failure did not go on from the call that met it";
    EXPECT_TRUE(server.connected.empty()) << "a peer that could not be listed was told connected";
    EXPECT_EQ(raw->drain_packets_calls, drains_before + 2) << "the pass whose kept batch failed again drained no packet";

    server.poll(); // the allocator answers again: the batch is still there, whole
    EXPECT_EQ(server.connected, (std::vector<std::uint64_t>{7}));
    EXPECT_TRUE(server.closed.empty());
}

namespace quic_close_kept_test {
/// The same server, whose handler of a close writes it down, then throws -- an int: nothing allocated.
struct Throwing : Server {
    using Server::Server;
    void
    dispatch(qb::io::async::quic::event::connection_closed const &event) override {
        closed.push_back(event.connection_id);
        throw 7;
    }
};
} // namespace quic_close_kept_test

/**
 * @test Under a close, a peer that cannot be listed is skipped, and what a handler throws after it still goes on
 * @brief A listing that fails under close() is not kept for a retry: its `connected` is skipped, and the batch goes on
 *        to the closes. The batch knows a listing's failure from a handler's exception by a mark the listing sets as it
 *        fails, read once: left set, the exception of a handler told later in the same batch was taken for a listing's
 *        failure -- skipped under a close, held by nobody -- and close() returned as if nothing had been thrown. One
 *        batch here: a peer whose listing is refused, then the listener's close, whose handler throws.
 */
TEST(QuicCloseAlloc, UnderACloseAHandlersExceptionAfterAPeerThatCannotBeListedStillGoesOn) {
    namespace t = quic_close_kept_test;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    auto       *raw = new qb::io::test::FakeQuicBackend;
    t::Throwing server{std::unique_ptr<qb::io::quic::backend>{raw}};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.connected.reserve(2);
    server.closed.reserve(2);
    raw->queued_events.push_back({t::backend_event::kind::connected, 7, 0, 0, "h3", {}});
    raw->queued_events.push_back({t::backend_event::kind::connection_closed, 0, 0, 0, {}, {}});

    quic_close_alloc_test::injection::fired = false;
    quic_close_alloc_test::injection::every = true;
    int thrown                              = 0;
    try {
        server.close();
    } catch (int value) {
        thrown = value;
    } catch (...) {
        thrown = -1;
    }
    quic_close_alloc_test::injection::every = false;
    EXPECT_TRUE(quic_close_alloc_test::injection::fired) << "the peer's listing did not try to allocate";
    EXPECT_EQ(thrown, 7) << "what the close's handler threw did not go on from close()";
    EXPECT_TRUE(server.connected.empty()) << "a peer that could not be listed was told connected";
    EXPECT_EQ(server.closed, (std::vector<std::uint64_t>{0}));
}

namespace quic_close_told_test {
using endpoint      = qb::io::async::quic::endpoint;
using backend_event = qb::io::quic::backend_event;
using kind          = backend_event::kind;

/// What an endpoint was told of its connections and their closes, kept with no allocation: the id, where the text's
/// bytes were, its size, and whether it is the text the case made (`size` times `fill`).
struct heard {
    char          what  = 0; ///< '+' a connection, '-' a close
    std::uint64_t id    = 0;
    char const   *at    = nullptr;
    std::size_t   size  = 0;
    bool          whole = false;
};
struct Told : endpoint {
    using endpoint::endpoint;
    std::array<heard, 16> log{};
    std::size_t           count = 0;

    void
    fail_now(std::string_view reason) {
        fail_transport(9, reason);
    }
    [[nodiscard]] std::size_t
    times(char what, std::uint64_t id) const noexcept {
        std::size_t n = 0;
        for (std::size_t i = 0; i < count; ++i)
            n += log[i].what == what && log[i].id == id;
        return n;
    }
    [[nodiscard]] heard const *
    first(char what, std::uint64_t id) const noexcept {
        for (std::size_t i = 0; i < count; ++i)
            if (log[i].what == what && log[i].id == id)
                return &log[i];
        return nullptr;
    }

protected:
    void
    put(char what, std::uint64_t id, std::string const &text, char fill) noexcept {
        if (count < log.size())
            log[count++] = {what, id, text.data(), text.size(), text.find_first_not_of(fill) == std::string::npos};
    }
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        put('+', ev.connection_id, ev.negotiated_alpn, 'a');
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        put('-', ev.connection_id, ev.reason_phrase, 'r');
    }
};

/// One call under the allocator's refusal of its `nth` allocation (counted from 0), whatever it throws swallowed;
/// whether the call reached that allocation.
template <typename Call>
bool
refusing(int nth, Call &&call) {
    quic_close_alloc_test::injection::fired     = false;
    quic_close_alloc_test::injection::countdown = nth;
    try {
        call();
    } catch (...) {
    }
    quic_close_alloc_test::injection::countdown = -1;
    return quic_close_alloc_test::injection::fired;
}
} // namespace quic_close_told_test

/**
 * @test A close is told once whatever an allocation does at its telling
 * @brief Each allocation of the drain that tells a close is refused in turn -- the close of a server's peer, a
 *        listener's own, a client's own, each with a reason longer than a string keeps in place --, then the endpoint is
 *        drained again with the allocator answering: the close is told once, with its reason whole. Copied into the
 *        event the endpoint tells, the reason cost an allocation, and one that failed lost the close: the state closed,
 *        the event consumed, nobody told. The batch is the endpoint's own and its text is moved: the handler is told the
 *        bytes the backend made.
 */
TEST(QuicCloseAlloc, ACloseIsToldOnceWhateverAnAllocationDoesAtItsTelling) {
    namespace t = quic_close_told_test;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    struct shape {
        char const   *name;
        bool          server;
        std::uint64_t closing;
    };
    for (const shape s : {shape{"a server's peer", true, 5}, shape{"a listener's own", true, 0}, shape{"a client's own", false, 0}}) {
        int sites = 0;
        for (int nth = 0;; ++nth) {
            SCOPED_TRACE(std::string(s.name) + ", allocation " + std::to_string(nth) + " of the call refused");
            auto   *raw = new qb::io::test::FakeQuicBackend;
            t::Told ep{std::unique_ptr<qb::io::quic::backend>{raw}};
            if (s.server) {
                ASSERT_TRUE(ep.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
                raw->queued_events.push_back({t::kind::connected, 5, 0, 0, "h3", {}});
                raw->stats.active_connections = 1;
                ep.poll();
                ASSERT_EQ(ep.times('+', 5), 1u);
            } else {
                ASSERT_TRUE(ep.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
            }
            raw->queued_events.push_back({t::kind::connection_closed, s.closing, 0, 7, std::string(200, 'r'), {}});
            char const *const made = raw->queued_events.back().text.data();
            if (s.server && s.closing == 0) // a listener's close is followed by its peers' in the backend's batch
                raw->queued_events.push_back({t::kind::connection_closed, 5, 0, 7, std::string(200, 'r'), {}});

            const bool met = t::refusing(nth, [&] { ep.poll(); });
            ep.poll(); // the allocator answers again: what a refused call left is told now
            ep.poll();
            ASSERT_EQ(ep.times('-', s.closing), 1u) << "the close was told " << ep.times('-', s.closing) << " times";
            if (s.server) {
                EXPECT_EQ(ep.times('-', 5), 1u) << "the close of the peer told connected was told " << ep.times('-', 5) << " times";
            }
            auto const *const close = ep.first('-', s.closing);
            EXPECT_EQ(close->size, 200u);
            EXPECT_TRUE(close->whole) << "the close was told without its reason";
            EXPECT_EQ(static_cast<void const *>(close->at), static_cast<void const *>(made)) << "the reason told is a copy";
            if (!met)
                break; // the call made no allocation of that rank: each one it makes was refused once
            ++sites;
            ASSERT_LT(nth, 64) << "the sweep does not end";
        }
        std::cout << "[  SWEEP   ] " << s.name << ": " << sites << " allocation(s) refused in turn at the telling\n";
    }
}

/**
 * @test A start leaves nothing bound, or stands, whatever an allocation does
 * @brief Huly QB-1389: each allocation of a `listen()` and of a `connect()` is refused in turn. One that throws -- the copy of
 *        a certificate's path among them -- leaves the socket unbound: the same start, the allocator answering, succeeds.
 */
TEST(QuicCloseAlloc, AStartThatThrowsLeavesNothingBoundWhateverItsAllocationsDo) {
    namespace t = quic_close_told_test;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    const std::filesystem::path certificate{std::string(64, 'c')};
    const std::filesystem::path key{std::string(64, 'k')};
    const qb::io::uri           listener{"quic://127.0.0.1:0"};
    const qb::io::uri           remote{"quic://127.0.0.1:4433"};
    for (const bool listens : {true, false}) {
        int refused = 0;
        for (int nth = 0;; ++nth) {
            SCOPED_TRACE(std::string(listens ? "listen()" : "connect()") + ", allocation " + std::to_string(nth) + " refused");
            t::Told    ep{std::make_unique<qb::io::test::FakeQuicBackend>()};
            const auto start = [&] {
                return listens ? ep.listen(listener, certificate, key) : ep.connect(remote);
            };
            bool       threw = true, answer = false;
            const bool met = t::refusing(nth, [&] {
                answer = start();
                threw  = false;
            });
            if (threw) {
                ++refused;
                EXPECT_FALSE(ep.is_open()) << "a start that threw left the endpoint open";
                EXPECT_TRUE(start()) << "a start that threw left the socket bound";
            } else {
                EXPECT_EQ(answer, ep.is_open());
            }
            if (!met)
                break; // the call made no allocation of that rank: each one it makes was refused once
            ASSERT_LT(nth, 64) << "the sweep does not end";
        }
        EXPECT_GE(refused, listens ? 2 : 1) << "no allocation of a start was refused";
        std::cout << "[  SWEEP   ] " << (listens ? "listen()" : "connect()") << ": " << refused << " allocation(s) whose refusal throws\n";
    }
}

/**
 * @test A start refused the memory of a watcher has started nothing
 * @brief Huly QB-1389: each allocation of a thread's first `listen()`, then of its first `connect()`, is refused in turn -- the
 *        registrations of the socket's watcher and of the timer are among them, which a later start of the thread takes from
 *        those an earlier one gave back --, on an endpoint never started, and on a closed one given a backend that the program
 *        started. A start that throws leaves the endpoint as it was, that backend's word included, and nothing on the loop; made
 *        again, it succeeds. It left the endpoint open, its backend started, without its reads or without its timer.
 */
TEST(QuicCloseAlloc, AStartRefusedAWatcherHasStartedNothing) {
    namespace t = quic_close_told_test;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    struct started {
        qb::io::test::FakeQuicBackend *raw = nullptr;
        std::unique_ptr<t::Told>       ep;
        bool const                     listens;

        started(bool as_a_server, bool given)
            : listens(as_a_server) {
            raw = new qb::io::test::FakeQuicBackend;
            std::unique_ptr<qb::io::quic::backend> its{raw};
            ep = std::make_unique<t::Told>(given ? std::make_unique<qb::io::test::FakeQuicBackend>() : std::move(its));
            if (!given)
                return;
            ep->close();
            raw->start_server(qb::io::endpoint{"127.0.0.1", 0}, {"h3"}, {});
            ep->set_backend(std::move(its));
            raw->queued_events.push_back({t::kind::connection_closed, 5, 0, 7, "told by the backend given", {}});
        }
        bool
        start() {
            return listens ? ep->listen(qb::io::uri{"quic://127.0.0.1:0"}, {}, {}) : ep->connect(qb::io::uri{"quic://127.0.0.1:4433"});
        }
    };
    using quic_close_alloc_test::injection::asked;
    for (const bool listens : {true, false})
        for (const bool given : {false, true}) {
            bool met = true;
            for (int nth = 0; met; ++nth) {
                ASSERT_LT(nth, 64) << "the sweep does not end";
                std::thread{[&] {
                    SCOPED_TRACE(std::string(listens ? "listen()" : "connect()")
                                 + (given ? ", a backend given since a close" : ", a first start") + ", allocation " + std::to_string(nth)
                                 + " refused");
                    qb::io::async::init();
                    static_cast<void>(qb::io::async::run(EVRUN_NOWAIT)); // the thread's loop is built
                    started    one{listens, given};
                    const auto registered = qb::io::async::listener::current.size();
                    const auto state      = one.ep->current_state();
                    const int  calls      = one.raw->start_server_calls + one.raw->start_client_calls;
                    const auto before     = asked;
                    bool       threw      = true;
                    met                   = t::refusing(nth, [&] {
                        EXPECT_TRUE(one.start());
                        threw = false;
                    });
                    if (!met) { // nothing was refused: what the start asks for
                        const auto first = asked - before;
                        EXPECT_EQ(qb::io::async::listener::current.size(), registered + 2) << "the socket's watcher and the timer";
                        one.ep.reset();
                        started    next{listens, given};
                        const auto again = asked;
                        EXPECT_TRUE(next.start());
                        EXPECT_EQ(first, asked - again + 2) << "the two registrations were not asked of the allocator: the case proves nothing";
                        return;
                    }
                    if (!threw)
                        return;
                    EXPECT_FALSE(one.ep->is_open()) << "a start that threw left the endpoint open";
                    EXPECT_EQ(static_cast<int>(one.ep->current_state()), static_cast<int>(state));
                    EXPECT_EQ(qb::io::async::listener::current.size(), registered) << "a start that threw left a watcher on the loop";
                    if (given && one.raw->configure_calls == 0) {
                        EXPECT_EQ(one.raw->start_server_calls + one.raw->start_client_calls, calls);
                        one.ep->poll();
                        EXPECT_EQ(one.ep->times('-', 5), 1u) << "what the backend given since the close had still to tell was dropped";
                    }
                    EXPECT_TRUE(one.start()) << "a start that threw left its socket bound, or its backend started";
                    EXPECT_TRUE(one.ep->is_open());
                }}.join();
            }
        }
}

/**
 * @test A batch kept after a refused listing is told with its texts whole
 * @brief The listing of a server's first peer is refused: the batch is kept -- that peer's `connected` and, behind it,
 *        its close, each with a text longer than a string keeps in place. The listing comes before anything is taken
 *        from the event, so the drain that follows tells both with the bytes the backend made: once, whole.
 */
TEST(QuicCloseAlloc, ABatchKeptAfterARefusedListingIsToldWithItsTextsWhole) {
    namespace t = quic_close_told_test;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    auto   *raw = new qb::io::test::FakeQuicBackend;
    t::Told ep{std::unique_ptr<qb::io::quic::backend>{raw}};
    ASSERT_TRUE(ep.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    raw->queued_events.push_back({t::kind::connected, 7, 0, 0, std::string(40, 'a'), {}});
    raw->queued_events.push_back({t::kind::connection_closed, 7, 0, 7, std::string(200, 'r'), {}});
    raw->stats.active_connections = 1;
    char const *const alpn_made   = raw->queued_events[0].text.data();
    char const *const reason_made = raw->queued_events[1].text.data();

    quic_close_alloc_test::injection::fired = false;
    quic_close_alloc_test::injection::every = true; // the listing is refused, whichever allocation of the call it is
    EXPECT_THROW(ep.poll(), std::bad_alloc);
    quic_close_alloc_test::injection::every = false;
    ASSERT_TRUE(quic_close_alloc_test::injection::fired) << "the listing of the first peer made no allocation";
    EXPECT_EQ(ep.count, 0u) << "something was told by the call whose listing was refused";
    ep.poll();
    ASSERT_EQ(ep.times('+', 7), 1u);
    ASSERT_EQ(ep.times('-', 7), 1u);
    EXPECT_TRUE(ep.first('+', 7)->whole && ep.first('+', 7)->size == 40u) << "the kept connection lost its ALPN";
    EXPECT_TRUE(ep.first('-', 7)->whole && ep.first('-', 7)->size == 200u) << "the kept close lost its reason";
    EXPECT_EQ(static_cast<void const *>(ep.first('+', 7)->at), static_cast<void const *>(alpn_made));
    EXPECT_EQ(static_cast<void const *>(ep.first('-', 7)->at), static_cast<void const *>(reason_made));
}

/**
 * @test A server whose first peer could not be listed is no more connected than before
 * @brief `current_state()` says `connected` once a peer is listed, not as its listing is tried: a listing the system
 *        refuses leaves the server listening until the drain that lists it (Huly QB-1400).
 */
TEST(QuicCloseAlloc, AServerThatCouldNotListItsFirstPeerIsStillListening) {
    namespace t = quic_close_told_test;
    using state = qb::io::async::quic::endpoint::state;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    auto   *raw = new qb::io::test::FakeQuicBackend;
    t::Told ep{std::unique_ptr<qb::io::quic::backend>{raw}};
    ASSERT_TRUE(ep.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    ASSERT_EQ(ep.current_state(), state::listening);
    raw->queued_events.push_back({t::kind::connected, 7, 0, 0, "h3", {}});
    quic_close_alloc_test::injection::fired = false;
    quic_close_alloc_test::injection::every = true;
    EXPECT_THROW(ep.poll(), std::bad_alloc);
    quic_close_alloc_test::injection::every = false;
    ASSERT_TRUE(quic_close_alloc_test::injection::fired) << "the listing of the first peer made no allocation";
    EXPECT_EQ(ep.current_state(), state::listening) << "connected, with no peer told";
    ep.poll();
    EXPECT_EQ(ep.times('+', 7), 1u);
    EXPECT_EQ(ep.current_state(), state::connected);
}

/**
 * @test A datagram's memory goes as the datagram is written, whatever waits behind it
 * @brief A flush writes at most `udp_tx_batch_size` datagrams, and a socket that is full stops it sooner: the rest of the
 *        batch waits. Each datagram written gives its payload back then, not with the last of its batch (Huly QB-1400).
 */
TEST(QuicCloseAlloc, AWrittenDatagramsMemoryGoesBeforeTheRestOfItsBatch) {
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    constexpr std::size_t size = 8000;
    qb::io::udp::socket   receiver;
    ASSERT_EQ(receiver.bind_v4(0, "127.0.0.1"), 0);
    qb::io::quic::settings settings;
    settings.udp_tx_batch_size        = 1; // one datagram a flush
    auto                         *raw = new qb::io::test::FakeQuicBackend;
    qb::io::async::quic::endpoint ep{std::unique_ptr<qb::io::quic::backend>{raw}, settings};
    ASSERT_TRUE(ep.connect(qb::io::uri{"quic://127.0.0.1:" + std::to_string(receiver.local_endpoint().port())}));
    for (int i = 0; i < 4; ++i) {
        qb::io::quic::packet packet;
        packet.remote = raw->last_remote;
        packet.local  = raw->last_local;
        packet.payload.assign(size, static_cast<std::byte>(i));
        raw->queued_packets.push_back(std::move(packet));
    }
    std::vector<char> got(size + 1);
    for (int i = 0; i < 4; ++i) {
        const auto held = qb::test::global_allocation::live();
        ep.poll();
        const auto left = qb::test::global_allocation::live();
        EXPECT_GT(held, left + size / 2) << "datagram " << i << " written, its payload kept behind those that wait"; // a drain makes a place
        qb::io::endpoint peer;
        ASSERT_EQ(receiver.read_timeout(got.data(), got.size(), peer, std::chrono::seconds(1)), static_cast<int>(size));
        EXPECT_EQ(got[0], static_cast<char>(i));
    }
}

/**
 * @test Under a close, a peer that cannot be listed is told nothing, and the others what is theirs
 * @brief A batch kept after a refused listing is told by the close that follows, whose listing is refused again: the
 *        peer's `connected` is skipped. What the batch holds of that peer was told all the same -- a stream, its data, of
 *        a connection the program never heard of. The events of a peer told connected before are still told. The peers
 *        are listed one a call, every allocation refused but the first's, until the list has to grow.
 */
TEST(QuicCloseAlloc, UnderACloseAPeerThatCannotBeListedIsToldNothing) {
    using quic_close_told_test::kind;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    constexpr std::uint64_t most = 64;
    struct Server final : qb::io::async::quic::endpoint {
        using endpoint::endpoint;
        std::array<int, most + 1> connections{}, streams{}, stops{}, ends{};
        void
        dispatch(qb::io::async::quic::event::connected const &ev) override {
            ++connections.at(ev.connection_id);
        }
        void
        dispatch(qb::io::async::quic::event::stream_started const &ev) override {
            ++streams.at(ev.connection_id);
        }
        void
        dispatch(qb::io::async::quic::event::peer_stop_sending const &ev) override {
            ++stops.at(ev.connection_id);
        }
        void
        dispatch(qb::io::async::quic::event::stream_closed const &ev) override {
            ++ends.at(ev.connection_id);
        }
    };
    auto  *raw = new qb::io::test::FakeQuicBackend;
    Server server{std::unique_ptr<qb::io::quic::backend>{raw}};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    raw->queued_events.push_back({kind::connected, 1, 0, 0, {}, {}});
    server.poll();
    ASSERT_EQ(server.connections[1], 1);

    std::uint64_t unlisted = 2;
    for (bool refused = false; !refused; ++unlisted) {
        ASSERT_LE(unlisted, most) << "no listing made an allocation";
        raw->queued_events.push_back({kind::connected, unlisted, 0, 0, {}, {}});
        for (const std::uint64_t peer : {unlisted, std::uint64_t{1}})
            for (const auto type : {kind::stream_started, kind::peer_stop_sending, kind::stream_closed})
                raw->queued_events.push_back({type, peer, 0, 0, {}, {}});
        quic_close_alloc_test::injection::every = true;
        try {
            server.poll();
        } catch (std::bad_alloc const &) {
            refused = true;
        }
        quic_close_alloc_test::injection::every = false;
        if (refused)
            break;
    }
    ASSERT_EQ(server.connections[unlisted], 0);
    const int before                        = server.streams[1];
    quic_close_alloc_test::injection::fired = false;
    quic_close_alloc_test::injection::every = true;
    bool threw                              = false;
    try {
        server.close();
    } catch (...) {
        threw = true;
    }
    quic_close_alloc_test::injection::every = false;
    EXPECT_FALSE(threw) << "close() let the refused listing go on";
    ASSERT_TRUE(quic_close_alloc_test::injection::fired) << "the listing of the peer was not tried again";
    server.poll();
    EXPECT_EQ(server.connections[unlisted], 0);
    EXPECT_EQ(server.streams[unlisted] + server.stops[unlisted] + server.ends[unlisted], 0) << "told of a connection never told connected";
    EXPECT_EQ(server.streams[1], before + 1) << "the events of the other peer, in the same batch";
    EXPECT_EQ(server.stops[1], before + 1);
    EXPECT_EQ(server.ends[1], before + 1);
}

namespace quic_close_replaced_test {
namespace t = quic_close_told_test;

/// A server that is given another backend from the handler of one of its events, some allocation of that call refused.
struct Server final : t::Told {
    using Told::dispatch;
    using Told::Told;
    std::unique_ptr<qb::io::quic::backend> next; ///< made before: the call alone is refused memory
    /// `next`, where the close told after the call starts the server again on it: a peer of the new start connects.
    qb::io::test::FakeQuicBackend *second    = nullptr;
    std::uint64_t                  at        = 0;
    int                            nth       = -1;                           ///< the allocation refused; -1: every one
    bool                           closes_it = false, as_it_drained = false; ///< from which handler, else the close of `at`
    bool                           replaced = false, met = false, listening = false;

    void
    replace() {
        using namespace quic_close_alloc_test;
        if (std::exchange(replaced, true))
            return;
        injection::fired     = false;
        injection::countdown = nth;
        injection::every     = nth < 0;
        set_backend(std::move(next));
        injection::every     = false;
        injection::countdown = -1;
        met                  = injection::fired;
    }
    void
    dispatch(qb::io::async::quic::event::stream_started const &) override {
        if (!closes_it)
            return;
        close(3, "over");
        replace();
    }
    void
    dispatch(qb::io::async::quic::event::drained const &) override {
        if (as_it_drained)
            replace();
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        Told::dispatch(ev);
        if (!closes_it && ev.connection_id == at)
            replace();
        else if (replaced && second != nullptr && !listening) {
            listening = listen(qb::io::uri{"quic://127.0.0.1:0"}, "", "");
            second->queued_events.push_back({quic_close_told_test::kind::connected, 9, 0, 0, {}, {}});
        }
    }
};

} // namespace quic_close_replaced_test

/**
 * @test The peers of a replaced backend are told their close whatever its allocations do
 * @brief A server closed -- by its listener's end, or by its program under a dispatch -- is given another backend from a
 *        handler: set_backend() takes out the closes still untold, and asks for memory to keep them. Refused, it let them
 *        go: three connections told connected, one told closed. Each allocation of the call is refused in turn, then all
 *        of them, with a backend put in place and with none, after a drain of the backend's events that failed and after
 *        none, and with a start from the next close's handler: each peer is told its close once, and what the new backend
 *        tells comes after them.
 */
TEST(QuicCloseAlloc, TheClosesOfAReplacedBackendAreToldWhateverItsAllocationsDo) {
    namespace t = quic_close_replaced_test;
    using t::t::kind;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    struct Row {
        char const   *from;
        std::uint64_t at;
        bool          closes_it, with_a_backend, restarts;
        bool          after_a_failure = false; ///< the drain before the one that tells the event throws
    };
    for (Row const &row :
         {Row{"the listener's close", 0, false, true, false}, Row{"the first peer's close", 1, false, true, false},
          Row{"the first peer's close, a start from the next", 1, false, true, true},
          Row{"the first peer's close, no backend given", 1, false, false, false},
          Row{"a stream's event, after a close() there", 0, true, true, false},
          Row{"a stream's event, after a close() there, no backend given", 0, true, false, false},
          Row{"a stream's event after a failed drain, after a close() there", 0, true, true, false, true},
          Row{"a stream's event after a failed drain, after a close() there, no backend given", 0, true, false, false, true}}) {
        int refused = 0;
        for (int nth = 0;; ++nth) {
            const bool all = refused < nth; // the sweep met its end: every allocation of the call, once
            SCOPED_TRACE(std::string(row.from) + (all ? ", every allocation refused" : ", allocation " + std::to_string(nth) + " refused"));
            auto     *raw = new qb::io::test::FakeQuicBackend;
            t::Server server{std::unique_ptr<qb::io::quic::backend>{raw}};
            ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
            for (std::uint64_t peer = 1; peer <= 3; ++peer)
                raw->queued_events.push_back({kind::connected, peer, 0, 0, {}, {}});
            raw->stats.active_connections = 3;
            server.poll();
            server.at        = row.at;
            server.closes_it = row.closes_it;
            server.nth       = all ? -1 : nth;
            if (row.with_a_backend) {
                auto second   = std::make_unique<qb::io::test::FakeQuicBackend>();
                server.second = row.restarts ? second.get() : nullptr;
                server.next   = std::move(second);
            }
            if (row.after_a_failure) {
                raw->event_drain_throws = 1;
                EXPECT_THROW(server.poll(), std::runtime_error);
            }
            if (row.closes_it) {
                raw->queued_events.push_back({kind::stream_started, 1, 0, 0, {}, {}});
            } else {
                for (std::uint64_t peer = 0; peer <= 3; ++peer)
                    raw->queued_events.push_back({kind::connection_closed, peer, 0, 0, {}, {}});
            }
            server.poll(); // one call: every close is its own to tell
            ASSERT_TRUE(server.replaced);
            for (std::uint64_t peer = 1; peer <= 3; ++peer)
                EXPECT_EQ(server.times('-', peer), 1u) << "peer " << peer << " told connected";
            EXPECT_LE(server.times('-', 0), 1u);
            if (row.restarts) {
                EXPECT_TRUE(server.listening);
                EXPECT_EQ(server.times('+', 9), 1u) << "the new backend's connection";
                ASSERT_GT(server.count, 0u);
                EXPECT_TRUE(server.log[server.count - 1].what == '+' && server.log[server.count - 1].id == 9)
                    << "something of the backend before is told after the new one's connection";
            }
            if (all) {
                EXPECT_TRUE(server.met) << "the call asked for no memory: the case proves nothing";
                break;
            }
            refused += server.met;
            ASSERT_LT(nth, 64) << "the sweep does not end";
        }
        std::cout << "[  SWEEP   ] " << row.from << ": " << refused << " allocation(s) refused in turn, then all of them\n";
    }
}

/**
 * @test The peers of a backend replaced out of any handler, its closes unread, are told by the loop or by the next start
 * @brief A server closed by its program while its backend's drain of events fails, then given another backend, or none,
 *        by the program too: that drain fails under set_backend() as well, and nothing keeps the closes. Each peer is
 *        told its close once, by the endpoint's timer with no further call, or by the listen() that comes first; and
 *        that listen() ends the debt: a failure of the new backend's drain tells no close to its own peers.
 */
TEST(QuicCloseAlloc, AReplacementOutOfAnyHandlerIsToldByTheLoopOrTheNextStart) {
    namespace t = quic_close_replaced_test;
    using t::t::kind;
    struct Row {
        char const *then;
        bool        with_a_backend, restarts;
    };
    for (Row const &row :
         {Row{"a backend put in place", true, false}, Row{"no backend given", false, false},
          Row{"a start on the backend put in place", true, true}}) {
        SCOPED_TRACE(row.then);
        auto     *raw = new qb::io::test::FakeQuicBackend;
        t::Server server{std::unique_ptr<qb::io::quic::backend>{raw}};
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        for (std::uint64_t peer = 1; peer <= 3; ++peer)
            raw->queued_events.push_back({kind::connected, peer, 0, 0, {}, {}});
        raw->stats.active_connections = 3;
        server.poll();
        ASSERT_EQ(server.count, 3u);
        raw->event_drain_throws = 1000;
        EXPECT_THROW(server.close(3, "over"), std::runtime_error);
        ASSERT_EQ(server.count, 3u) << "the close told something: the case proves nothing";
        auto  next   = row.with_a_backend ? std::make_unique<qb::io::test::FakeQuicBackend>() : nullptr;
        auto *second = next.get();
        server.set_backend(std::move(next));
        if (row.restarts) {
            ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
            second->queued_events.push_back({kind::connected, 9, 0, 0, {}, {}});
            server.poll();
            ASSERT_EQ(server.times('+', 9), 1u);
            second->event_drain_throws = 1;
            EXPECT_THROW(server.poll(), std::runtime_error);
            server.poll();
            EXPECT_EQ(server.times('-', 9), 0u) << "a live peer told the close of the backend before its own";
        } else {
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (server.count < 6 && std::chrono::steady_clock::now() < until) {
                qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        for (std::uint64_t peer = 1; peer <= 3; ++peer)
            EXPECT_EQ(server.times('-', peer), 1u) << "peer " << peer << " told connected";
    }
}

/**
 * @test The peers of a backend replaced as a failed drain ends are told by the loop
 * @brief A close() whose drain of events fails, then the pass of the loop that tries again and fails too: its `drained`
 *        handler gives the endpoint another backend, or none, every allocation of that call refused. Each peer is told its
 *        close once, with no further call of the program's.
 */
TEST(QuicCloseAlloc, AReplacementAsAFailedPassOfTheLoopEndsIsToldByTheNextOne) {
    namespace t = quic_close_replaced_test;
    using t::t::kind;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    for (const bool with_a_backend : {true, false}) {
        SCOPED_TRACE(with_a_backend ? "a backend put in place" : "no backend given");
        auto     *raw = new qb::io::test::FakeQuicBackend;
        t::Server server{std::unique_ptr<qb::io::quic::backend>{raw}};
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        for (std::uint64_t peer = 1; peer <= 3; ++peer)
            raw->queued_events.push_back({kind::connected, peer, 0, 0, {}, {}});
        raw->stats.active_connections = 3;
        server.poll();
        ASSERT_EQ(server.count, 3u);
        raw->event_drain_throws = 1000;
        EXPECT_THROW(server.close(3, "over"), std::runtime_error);
        ASSERT_EQ(server.count, 3u) << "the close told something: the case proves nothing";
        server.next          = with_a_backend ? std::make_unique<qb::io::test::FakeQuicBackend>() : nullptr;
        server.as_it_drained = true;
        const auto until     = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (server.count < 6 && std::chrono::steady_clock::now() < until) {
            qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ASSERT_TRUE(server.replaced) << "no pass of the loop tried again";
        for (std::uint64_t peer = 1; peer <= 3; ++peer)
            EXPECT_EQ(server.times('-', peer), 1u) << "peer " << peer << " told connected";
    }
}

namespace quic_close_named_test {

/// Whether the endpoint names a batch being told: its pointer to the row of the function that tells it (`_telling`). The
/// member points to a private type of the endpoint: it is read through a door of its own, which never spells that type.
[[nodiscard]] bool names_a_batch(qb::io::async::quic::endpoint const &ep) noexcept;

template <auto Member>
struct door {
    [[nodiscard]] friend bool
    names_a_batch(qb::io::async::quic::endpoint const &ep) noexcept {
        return ep.*Member != nullptr;
    }
};

/// A server that counts, under its handler of `connected`, the times a batch is named.
struct Server : quic_close_kept_test::Server {
    using quic_close_kept_test::Server::Server;
    int named_under_a_handler = 0;
    void
    dispatch(qb::io::async::quic::event::connected const &event) override {
        if (names_a_batch(*this))
            ++named_under_a_handler;
        quic_close_kept_test::Server::dispatch(event);
    }
};

} // namespace quic_close_named_test

template struct quic_close_named_test::door<&qb::io::async::quic::endpoint::_telling>;

/**
 * @test The endpoint names no batch once the drain that told it returned or threw
 * @brief Huly QB-1284: the batch being told is named by a row in the frame of the function that tells it, and by one
 *        pointer of the endpoint to that row -- set while the batch's handlers run, and no longer. A listing that fails
 *        outside a close keeps the batch and lets what was thrown leave that function: the pointer is cleared on that way
 *        out too. Left set, it named the row of a frame that was gone, and the next close, failed transport or replaced
 *        backend wrote through it. Read through a door on the pointer: no batch before any drain; none after a drain
 *        whose listing failed and threw; the batch under the handler the retry runs; none after that drain.
 */
TEST(QuicCloseAlloc, TheEndpointNamesNoBatchOnceTheDrainThatToldItReturnedOrThrew) {
    namespace t = quic_close_named_test;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    auto     *raw = new qb::io::test::FakeQuicBackend;
    t::Server server{std::unique_ptr<qb::io::quic::backend>{raw}};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.connected.reserve(2);
    EXPECT_FALSE(t::names_a_batch(server)) << "before any drain";

    raw->queued_events.push_back({quic_close_kept_test::backend_event::kind::connected, 7, 0, 0, "h3", {}});
    raw->stats.active_connections           = 1;
    quic_close_alloc_test::injection::fired = false;
    quic_close_alloc_test::injection::every = true; // the listing is refused: the batch is kept, the call throws
    EXPECT_THROW(server.poll(), std::bad_alloc);
    quic_close_alloc_test::injection::every = false;
    ASSERT_TRUE(quic_close_alloc_test::injection::fired) << "the listing of the first peer made no allocation";
    ASSERT_TRUE(server.connected.empty()) << "the peer was told: its listing was not refused, the case proves nothing";
    EXPECT_FALSE(t::names_a_batch(server)) << "the batch kept after a listing that failed is still named, by the row of a frame that is gone";

    server.poll(); // the kept batch is told
    EXPECT_EQ(server.connected, (std::vector<std::uint64_t>{7}));
    EXPECT_EQ(server.named_under_a_handler, 1) << "under its handler the batch being told is not named";
    EXPECT_FALSE(t::names_a_batch(server)) << "after the drain that told the kept batch";
}

/**
 * @test A failed transport's own close is told once whatever its allocations do
 * @brief A transport that fails keeps its close to tell, and tells it at once where that cannot be allocated. The words
 *        of the close told at once were built in the same try as the telling: a second allocation that failed lost the
 *        close -- the transport failed, the state closed, nobody told. They are built apart, and where they cannot be
 *        the close is told without them. Each allocation of the failing call is refused in turn, then all of them: a
 *        client's and a server's own close is told once.
 */
TEST(QuicCloseAlloc, AFailedTransportsOwnCloseIsToldOnceWhateverItsAllocationsDo) {
    namespace t = quic_close_told_test;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    const std::string reason(200, 'r');
    for (const bool server : {false, true}) {
        int sites = 0;
        for (int nth = 0;; ++nth) { // nth < 0 after the sweep: every allocation refused
            SCOPED_TRACE(std::string(server ? "a server" : "a client") + ", allocation " + std::to_string(nth) + " of the call refused");
            auto   *raw = new qb::io::test::FakeQuicBackend;
            t::Told ep{std::unique_ptr<qb::io::quic::backend>{raw}};
            if (server) {
                ASSERT_TRUE(ep.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
                raw->queued_events.push_back({t::kind::connected, 5, 0, 0, "h3", {}});
                raw->stats.active_connections = 1;
                ep.poll();
                ASSERT_EQ(ep.times('+', 5), 1u);
            } else {
                ASSERT_TRUE(ep.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
            }
            const bool met = t::refusing(nth, [&] { ep.fail_now(reason); });
            ep.poll(); // the allocator answers again
            ep.poll();
            EXPECT_EQ(ep.times('-', 0), 1u) << "the transport's own close was told " << ep.times('-', 0) << " times";
            EXPECT_LE(ep.times('-', 5), 1u);
            if (!met)
                break; // the call made no allocation of that rank
            ++sites;
            ASSERT_LT(nth, 64) << "the sweep does not end";
        }
        {
            SCOPED_TRACE(std::string(server ? "a server" : "a client") + ", every allocation of the call refused");
            auto   *raw = new qb::io::test::FakeQuicBackend;
            t::Told ep{std::unique_ptr<qb::io::quic::backend>{raw}};
            if (server) {
                ASSERT_TRUE(ep.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
            } else {
                ASSERT_TRUE(ep.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
            }
            quic_close_alloc_test::injection::fired = false;
            quic_close_alloc_test::injection::every = true;
            try {
                ep.fail_now(reason);
            } catch (...) {
            }
            quic_close_alloc_test::injection::every = false;
            EXPECT_TRUE(quic_close_alloc_test::injection::fired) << "the failing transport asked for no allocation";
            ep.poll();
            ep.poll();
            ASSERT_EQ(ep.times('-', 0), 1u) << "two allocations failed in a row and the transport's close was told " << ep.times('-', 0)
                                            << " times";
            EXPECT_EQ(ep.first('-', 0)->size, 0u) << "told without the words that could not be built";
        }
        std::cout << "[  SWEEP   ] a " << (server ? "server" : "client") << "'s failing transport: " << sites
                  << " allocation(s) refused in turn, then all of them\n";
    }
}

namespace quic_close_withdrawn_test {
using endpoint = qb::io::async::quic::endpoint;

/// A client that its handler of a stream's data closes -- the endpoint, or its connection --, every allocation refused until the
/// close is told; its handler of the close puts `next` in place of its backend: none when it is null.
struct Client : endpoint {
    using endpoint::endpoint;
    std::unique_ptr<qb::io::quic::backend> next;
    bool                                   connection = false; ///< The connection is closed: `close_connection()`.
    bool                                   again      = false; ///< The handler of the close connects again, on `next`...
    bool                                   connected  = false; ///< ...and that `connect()` returned true.
    int                                    closes     = 0;     ///< Closes told...
    int                                    nested     = 0;     ///< ...while the data's handler was in its close.
    bool                                   closing    = false; ///< Whether that close runs.

protected:
    void
    dispatch(qb::io::async::quic::event::stream_data const &) override {
        closing                                 = true;
        quic_close_alloc_test::injection::every = true;
        connection ? close_connection(0, 3, "over") : close(3, "over");
        quic_close_alloc_test::injection::every = false;
        closing                                 = false;
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &) override {
        quic_close_alloc_test::injection::every = false;
        nested += closing;
        if (++closes != 1)
            return;
        set_backend(std::move(next));
        if (again)
            connected = connect(qb::io::uri{"quic://127.0.0.1:4433"});
    }
};

/// A client's backend that the program started itself (Huly QB-1389).
[[nodiscard]] qb::io::test::FakeQuicBackend *
started_by_the_program() {
    auto backend = std::make_unique<qb::io::test::FakeQuicBackend>();
    backend->start_client(qb::io::endpoint{"127.0.0.1", 0}, qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, {});
    return backend.release();
}

/// One read of the client: a datagram arrives, its backend answers with a stream's data and with a packet that the
/// system refuses. The data's handler calls its close, which writes that packet first: the transport fails there, and its
/// close, with no memory to keep it, is told at once. `given`: the backend closed on is one the program started, put in
/// place of the endpoint's first.
void
closes_under_a_read(Client &client, qb::io::test::FakeQuicBackend &first, bool given = false) {
    qb::io::async::init();
    qb::io::udp::socket peer;
    ASSERT_TRUE(peer.init(AF_INET));
    ASSERT_EQ(peer.bind_v4(0, "127.0.0.1"), 0);
    qb::io::endpoint at;
    at.as_in("127.0.0.1", peer.local_endpoint().port());
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:" + std::to_string(at.port())}));
    client.poll();
    auto *const its = given ? started_by_the_program() : &first;
    if (given)
        client.set_backend(std::unique_ptr<qb::io::quic::backend>{its});
    auto &wire = *its;

    qb::io::quic::packet refused;
    refused.remote = at;
    refused.payload.assign(qb::io::udp::socket::MaxDatagramSize + 8192, std::byte{'z'});
    wire.queued_packets.push_back(std::move(refused));
    wire.queued_events.push_back({qb::io::quic::backend_event::kind::stream_data, 0, 0, 0, {}, {std::byte{'x'}}});
    qb::io::endpoint to;
    to.as_in("127.0.0.1", client.local_endpoint().port());
    const char byte = 'd';
    ASSERT_EQ(peer.write(&byte, 1, to), 1);
    for (const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
         client.closes == 0 && std::chrono::steady_clock::now() < until;) {
        qb::io::async::run(EVRUN_NOWAIT);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(client.nested, 1) << "the failed transport's close was not told inside the close: the case proves nothing";
}
} // namespace quic_close_withdrawn_test

/**
 * @test close() closes the backend that is in place when it reaches it: none, once a handler withdrew it
 * @brief Under a read's handler, close() first writes what the read owes. The system may refuse that packet: the
 *        transport fails, and where there is no memory to keep its close, the close is told there. Its handler may take
 *        the backend away (`set_backend(nullptr)`): close() reads it again, and calls none.
 */
TEST(QuicCloseAlloc, ACloseWhoseBackendAHandlerWithdrewCallsNone) {
    namespace t = quic_close_withdrawn_test;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    auto     *raw = new qb::io::test::FakeQuicBackend;
    t::Client client{std::unique_ptr<qb::io::quic::backend>{raw}};
    ASSERT_NO_FATAL_FAILURE(t::closes_under_a_read(client, *raw));

    EXPECT_EQ(client.backend(), nullptr);
    EXPECT_FALSE(client.is_open());
    client.poll();
    EXPECT_EQ(client.closes, 1);
}

/**
 * @test The same close leaves alone the backend that a handler put in place of its own
 * @brief The one put in place was never started, and has no connection to close, or the program started it, and it is
 *        that backend's connection, not the one closed (Huly QB-1389). The next start starts it.
 */
TEST(QuicCloseAlloc, ACloseWhoseBackendAHandlerReplacedLeavesTheNewOneAlone) {
    namespace t = quic_close_withdrawn_test;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    for (const int started : {0, 1}) {
        SCOPED_TRACE(started ? "one the program started" : "one nobody started");
        auto     *raw    = new qb::io::test::FakeQuicBackend;
        auto     *second = new qb::io::test::FakeQuicBackend;
        t::Client client{std::unique_ptr<qb::io::quic::backend>{raw}};
        client.next.reset(second);
        if (started)
            second->start_client(qb::io::endpoint{"127.0.0.1", 0}, qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, {});
        ASSERT_NO_FATAL_FAILURE(t::closes_under_a_read(client, *raw));

        ASSERT_EQ(client.backend(), second);
        EXPECT_EQ(second->close_calls, 0) << "a backend that this close was not called on was closed";
        EXPECT_FALSE(client.is_open());
        client.poll();
        EXPECT_EQ(client.closes, 1);
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        EXPECT_EQ(second->start_client_calls, started + 1);
        client.close();
        EXPECT_EQ(second->close_calls, 1);
    }
}

/**
 * @test close_connection() closes a connection of the backend it was called on, or none
 * @brief The write that comes before it may fail the transport, as in the two cases above. The handler of that close withdraws
 *        the backend, puts another in its place -- started by the program or not --, or connects again on it, which a `close()`
 *        under way would refuse: the connection named was the first transport's, and nothing of the next one is closed (Huly
 *        QB-1398). So for a connection of a backend that the program started, which the endpoint asks (Huly QB-1389).
 */
TEST(QuicCloseAlloc, AConnectionsCloseLeavesAloneTheBackendAHandlerPutInPlace) {
    namespace t = quic_close_withdrawn_test;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    enum class next { not_started, started_by_the_program, connected_again };
    for (const bool given : {false, true})
        for (const auto how : {next::not_started, next::started_by_the_program, next::connected_again}) {
            SCOPED_TRACE((given ? "closed on one the program started, then " : "closed on the endpoint's, then ")
                         + std::to_string(static_cast<int>(how)));
            const bool again  = how == next::connected_again;
            auto      *raw    = new qb::io::test::FakeQuicBackend;
            auto      *second = how == next::started_by_the_program ? t::started_by_the_program() : new qb::io::test::FakeQuicBackend;
            t::Client  client{std::unique_ptr<qb::io::quic::backend>{raw}};
            client.connection = true;
            client.again      = again;
            client.next.reset(second);
            ASSERT_NO_FATAL_FAILURE(t::closes_under_a_read(client, *raw, given));

            ASSERT_EQ(client.backend(), second);
            EXPECT_EQ(client.connected, again);
            EXPECT_EQ(second->close_connection_calls, 0) << "the close of a connection that ended closed one of the next transport";
            EXPECT_EQ(client.is_open(), again);
            client.poll();
            EXPECT_EQ(client.closes, 1);
            EXPECT_EQ(client.is_open(), again);
        }
}
TEST(QuicCloseAlloc, AConnectionsCloseWhoseBackendAHandlerWithdrewCallsNone) {
    namespace t = quic_close_withdrawn_test;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    for (const bool given : {false, true}) {
        SCOPED_TRACE(given ? "closed on one the program started" : "closed on the endpoint's");
        auto     *raw = new qb::io::test::FakeQuicBackend;
        t::Client client{std::unique_ptr<qb::io::quic::backend>{raw}};
        client.connection = true;
        ASSERT_NO_FATAL_FAILURE(t::closes_under_a_read(client, *raw, given));

        EXPECT_EQ(client.backend(), nullptr);
        EXPECT_FALSE(client.is_open());
        client.poll();
        EXPECT_EQ(client.closes, 1);
    }
}

/**
 * @test A registry of few slots asks for the memory of its sessions and of its table, no more
 * @brief Huly QB-1284: 64 connections of 4 streams admitted, one stream taken out of each, then every other connection
 *        closed: the registry asks for memory as many times as a plain table of the same keys, taken in in the same
 *        order, with a session made for each. Nothing is listed for the closes to come, which walk so small a table.
 */
TEST(QuicCloseAlloc, ARegistryOfFewSlotsAsksForTheMemoryOfItsTableAndNoMore) {
    using namespace quic_close_alloc_count_test;
    using quic_close_alloc_test::key;
    using quic_close_alloc_test::injection::asked;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in operations of its own";
    constexpr std::uint64_t connections = 64, streams = 4;
    const auto              each = [](auto &&call) {
        for (std::uint64_t c = 1; c <= connections; ++c)
            for (std::uint64_t s = 0; s < streams; ++s)
                call(c, 4 * s);
    };
    qb::unordered_map<key, std::shared_ptr<Session>, qb::io::async::quic::stream_key_hash> table;
    Registry                                                                               registry;

    asked = 0;
    each([&](std::uint64_t c, std::uint64_t s) { table.emplace(key{c, s}, std::make_shared<Session>(s)); });
    const std::size_t of_the_table = std::exchange(asked, 0);
    ASSERT_GE(of_the_table, 2 * connections * streams) << "the allocations are not counted: the case proves nothing";
    each([&](std::uint64_t c, std::uint64_t s) { static_cast<void>(registry.registerSession(c, s)); });
    EXPECT_EQ(std::exchange(asked, 0), of_the_table) << "the admissions";
    ASSERT_EQ(registry.session_count(), table.size());
    ASSERT_EQ(registry.sessions().bucket_count(), table.bucket_count());
    for (std::uint64_t c = 1; c <= connections; ++c)
        registry.unregisterSession(c, 0);
    EXPECT_EQ(std::exchange(asked, 0), 0u) << "the sessions taken out";
    for (std::uint64_t c = 1; c <= connections; c += 2)
        registry.clearSessions(c);
    EXPECT_EQ(std::exchange(asked, 0), 0u) << "the closes";
    EXPECT_EQ(registry.session_count(), connections * (streams - 1) / 2);
}

/**
 * @test A connection's close in a table of few slots asks for no memory
 * @brief Huly QB-1284: every allocation refused, the first session it lets go takes out, in its destructor, the session a
 *        walk holding its place would read next. Every session of the connection is let go, the one taken out too, and no
 *        other connection's.
 */
TEST(QuicCloseAlloc, AConnectionsCloseInASmallTableAsksForNoMemory) {
    using namespace quic_close_alloc_test;
    if (debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    Registry registry;
    for (std::uint64_t c = 1; c <= 8; ++c)
        for (std::uint64_t s = 0; s < 4; ++s)
            ASSERT_NE(registry.registerSession(c, 4 * s), nullptr);
    std::uint64_t      closing = 0;
    std::optional<key> next;
    for (std::uint64_t c = 1; c <= 8 && !next; ++c)
        if ((next = walked_after_first_of(registry, c)))
            closing = c;
    ASSERT_TRUE(next.has_value());
    registry.on_destroyed = [&registry, taken = *next](Session &) {
        injection::every = false; // the destructor's own allocations are not the close's
        registry.unregisterSession(taken.connection_id, taken.stream_id);
        injection::every = true;
    };
    injection::fired = false;
    injection::every = true;
    registry.clearSessions(closing);
    injection::every = false;
    EXPECT_FALSE(injection::fired) << "the close asked for memory";
    EXPECT_FALSE(registry.on_destroyed) << "no session of the connection was destroyed by its close";
    EXPECT_EQ(registry.session(next->connection_id, next->stream_id), nullptr);
    for (std::uint64_t s = 0; s < 4; ++s)
        EXPECT_EQ(registry.session(closing, 4 * s), nullptr) << "a session of the closed connection is left";
    EXPECT_EQ(registry.session_count(), 8u * 4u - 4u - (next->connection_id == closing ? 0u : 1u));
}

/**
 * @test A close whose list of what it has left is refused lets as many sessions go
 * @brief Huly QB-1284: the first session the close lets go admits another on its connection, in its destructor: the
 *        admission lists first what the close has left, and that allocation fails. The close lets as many sessions of the
 *        connection go as it had left, each found again in the table, and no other connection's.
 */
TEST(QuicCloseAlloc, ACloseWhoseListIsRefusedLetsAsManySessionsGo) {
    using namespace quic_close_alloc_test;
    if (debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    Registry registry;
    for (std::uint64_t c = 1; c <= 3; ++c)
        for (std::uint64_t s = 0; s < 6; ++s)
            ASSERT_NE(registry.registerSession(c, 4 * s), nullptr);
    bool admitted         = false;
    registry.on_destroyed = [&](Session &) {
        injection::fired     = false;
        injection::countdown = 0; // the first allocation the admission makes
        admitted             = registry.registerSession(2, 100) != nullptr;
        injection::countdown = -1;
    };
    registry.clearSessions(2);
    EXPECT_FALSE(registry.on_destroyed);
    EXPECT_TRUE(injection::fired) << "the admission asked for no memory: the case proves nothing";
    EXPECT_TRUE(admitted) << "the allocation that failed is the admission's own: the case proves nothing";
    std::size_t left = 0;
    for (auto const &[k, session] : registry.sessions())
        left += k.connection_id == 2;
    EXPECT_EQ(left, 1u) << "the close let go fewer or more sessions than it had left";
    EXPECT_EQ(registry.session_count(), 2u * 6u + 1u);
}

/**
 * @test A connection's close in a large table, its index or its list of ids refused, lets its sessions go in the table
 * @brief Huly QB-1284: the second close of small connections in a table of many slots makes an index, and the ones after
 *        read their streams' ids there, listed past those the stack holds. Every allocation of each refused in turn, the
 *        close walks the table: every session of the connection is let go, and no other connection's.
 */
TEST(QuicCloseAlloc, ACloseInALargeTableWalksWhenItsIndexOrItsListIsRefused) {
    using namespace quic_close_alloc_test;
    if (debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    Registry registry;
    registry.sessions().rehash(8192);
    constexpr std::uint64_t many = 80;
    std::size_t             held = 0;
    for (std::uint64_t c = 1; c <= 6; ++c)
        for (std::uint64_t s = 0; s < many; ++s, ++held)
            ASSERT_NE(registry.registerSession(c, 4 * s), nullptr);
    const auto close = [&](std::uint64_t connection_id, bool refused) {
        injection::fired = false;
        injection::every = refused;
        registry.clearSessions(connection_id);
        injection::every = false;
        held -= many;
        EXPECT_EQ(registry.session_count(), held) << "connection " << connection_id;
        for (std::uint64_t s = 0; s < many; ++s)
            EXPECT_EQ(registry.session(connection_id, 4 * s), nullptr);
        return injection::fired;
    };
    close(1, false);
    EXPECT_TRUE(close(2, true)) << "the close asked for no index: the case proves nothing";
    close(3, false); // makes it
    EXPECT_TRUE(close(4, true)) << "the close asked for no list of ids: the case proves nothing";
    close(5, false);
    close(6, false);
    EXPECT_EQ(registry.session_count(), 0u);
}

/**
 * @test clearSessions() lets every session go and asks for no memory
 * @brief Huly QB-1284: every allocation under it would fail; the first session it lets go takes a sibling out, in its
 *        destructor, which finds none in the registry. Every session is let go once.
 */
TEST(QuicCloseAlloc, ClearSessionsLetsEverySessionGoAndAsksForNoMemory) {
    using namespace quic_close_alloc_test;
    if (debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    Registry registry;
    for (std::uint64_t c = 1; c <= 8; ++c)
        for (std::uint64_t s = 0; s < 4; ++s)
            ASSERT_NE(registry.registerSession(c, 4 * s), nullptr);
    auto second = registry.sessions().begin();
    ++second;
    ASSERT_NE(second, registry.sessions().end());
    registry.on_destroyed = [&registry, taken = second->first](Session &) {
        registry.unregisterSession(taken.connection_id, taken.stream_id);
    };
    injection::fired     = false;
    injection::countdown = 0;
    registry.clearSessions();
    injection::countdown = -1;
    EXPECT_FALSE(injection::fired) << "clearSessions() asked for memory";
    EXPECT_FALSE(registry.on_destroyed);
    EXPECT_EQ(registry.session_count(), 0u);
    EXPECT_EQ(registry.__taken_out_count__(), 0u);
}

namespace quic_close_alloc_room_test {

class Server;
class Session : public qb::io::async::quic::client<Session, Server> {
public:
    using qb::io::async::quic::client<Session, Server>::client;
};
class Server : public qb::io::async::quic::server<Server, Session> {};

/// What the registration of one more stream asks of the allocator.
inline std::size_t
asked_by_a_registration(Server &server, std::uint64_t connection_id) {
    namespace injection = quic_close_alloc_test::injection;
    injection::asked    = 0;
    static_cast<void>(server.registerSession(connection_id, 0));
    return injection::asked;
}

} // namespace quic_close_alloc_room_test

/**
 * @test The session registered after clearSessions() asks for what it asked before it
 * @brief Huly QB-1284: the table leaves a server's registry for the clear, and its room comes back: the first session of a
 *        connector's next connection makes no table again.
 */
TEST(QuicCloseAlloc, ASessionAfterAWholeClearFindsTheRoomTheTableHad) {
    using namespace quic_close_alloc_room_test;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    qb::io::async::init();
    Server server;
    for (std::uint64_t c = 1; c <= 10; ++c)
        ASSERT_NE(server.registerSession(c, 0), nullptr);
    const std::size_t before = asked_by_a_registration(server, 11); // a table with room
    ASSERT_GT(before, 0u);
    server.clearSessions();
    ASSERT_EQ(server.session_count(), 0u);
    EXPECT_EQ(asked_by_a_registration(server, 1), before);
    server.clearSessions();
    server.clearSessions(); // empty: nothing to give back
    EXPECT_EQ(asked_by_a_registration(server, 1), before);
}

namespace quic_close_alloc_end_test {

struct Registry;

/// The stream ids of the sessions destroyed, in that order: storage reserved before any allocation is made to fail.
inline std::vector<std::uint64_t> order;

struct Session : public qb::io::async::quic::client<Session, Registry> {
    using Base = qb::io::async::quic::client<Session, Registry>;
    using Base::Base;
    ~Session() noexcept {
        order.push_back(id());
    }
};

/// A registry with no destructor of its own, as qb's facades: its sessions are let go by the registry's.
struct Registry : public qb::io::async::quic::io_handler<Registry, Session> {};

/// A value of a plain table, recording its destruction as a session does.
struct probe {
    std::uint64_t id = 0;
    ~probe() {
        order.push_back(id);
    }
};

} // namespace quic_close_alloc_end_test

/**
 * @test A registry destroyed while every allocation fails lets its sessions go, in its table's order
 * @brief Huly QB-1284: the registry's destructor lets every session go in its body, in the order the table's own
 *        destruction let them go -- 3.3.0's, a table of the same keys taken in in the same order --, and allocates
 *        nothing to do it: with every allocation refused, each session is destroyed once, in that order.
 */
TEST(QuicCloseAlloc, ARegistryDestroyedWhileEveryAllocationFailsLetsItsSessionsGoInItsTablesOrder) {
    using namespace quic_close_alloc_end_test;
    using qb::io::async::quic::stream_key;
    using quic_close_alloc_test::injection::every;
    using quic_close_alloc_test::injection::fired;
    order.clear();
    order.reserve(256);
    {
        qb::unordered_map<stream_key, std::shared_ptr<probe>, qb::io::async::quic::stream_key_hash> table;
        for (std::uint64_t c = 1; c <= 4; ++c)
            for (std::uint64_t s = 0; s < 8; ++s) {
                auto value = std::make_shared<probe>();
                value->id  = 64 * c + 4 * s;
                table.emplace(stream_key{c, 64 * c + 4 * s}, std::move(value));
            }
        table = {};
    }
    const std::vector<std::uint64_t> table_order = order;
    ASSERT_EQ(table_order.size(), 32u);
    order.clear();
    auto registry = std::make_unique<Registry>();
    for (std::uint64_t c = 1; c <= 4; ++c)
        for (std::uint64_t s = 0; s < 8; ++s)
            ASSERT_NE(registry->registerSession(c, 64 * c + 4 * s), nullptr);
    order.clear();
    fired = false;
    every = true; // from here, every allocation fails
    registry.reset();
    every = false;
    EXPECT_FALSE(fired) << "the registry's destruction asked for an allocation";
    EXPECT_EQ(order, table_order) << "the registry let its sessions go in another order";
}

/**
 * @test A session its program owns, let go with no room for its notice of the registry, is disposed of there
 * @brief Huly QB-1284: the notice says, at a `dispose()` made later, whether the registry is still there. With none, that
 *        `dispose()` would read a registry that may be gone: the session is disposed of as it is let go.
 */
TEST(QuicCloseAlloc, ASessionItsProgramOwnsLetGoWithNoRoomForItsNoticeIsDisposedOf) {
    using namespace quic_close_alloc_end_test;
    using quic_close_alloc_test::injection::every;
    using quic_close_alloc_test::injection::fired;
    order.clear();
    order.reserve(4);
    auto registry = std::make_unique<Registry>();
    ASSERT_NE(registry->registerSession(1, 0), nullptr);
    ASSERT_NE(registry->registerSession(2, 0), nullptr);
    const auto with_no_room = registry->session_handle(1, 0);
    const auto with_room    = registry->session_handle(2, 0);
    fired                   = false;
    every                   = true;
    registry->clearSessions(1);
    every = false;
    EXPECT_TRUE(fired) << "nothing was asked for: the case shows nothing";
    EXPECT_FALSE(with_no_room->is_connected());
    registry->clearSessions(2);
    EXPECT_TRUE(with_room->is_connected());
    registry.reset();
    with_no_room->dispose();
    with_room->dispose();
    EXPECT_FALSE(with_room->is_connected());
}

namespace quic_close_alloc_unmade_test {
namespace injection          = quic_close_alloc_test::injection;
constexpr std::uint64_t peer = 42;

class Server;

/// A session that reads lines, counted while it lives.
class Session : public qb::io::async::quic::client<Session, Server> {
public:
    using Protocol         = qb::protocol::text::command<Session>;
    static inline int made = 0, alive = 0;

    Session(Server &server, std::uint64_t stream_id)
        : qb::io::async::quic::client<Session, Server>(server, stream_id) {
        ++made;
        ++alive;
    }
    ~Session() {
        --alive;
    }
    void on(Protocol::message &&line);
};
/// A server that arms the allocator's refusal at a datagram: the next event is the first data of a stream.
class Server : public qb::io::async::quic::server<Server, Session> {
public:
    using qb::io::async::quic::server<Server, Session>::server;
    int                      nth = -1;
    std::vector<std::string> read;

    void
    on(qb::io::async::quic::event::datagram const &) {
        injection::fired     = false;
        injection::countdown = nth;
    }
};
inline void
Session::on(Protocol::message &&line) {
    server().read.emplace_back(line.text);
}

/// A server over the fake backend, its peer connected. A reset tells no close: what was queued before it still comes.
struct Rig {
    qb::io::test::FakeQuicBackend *raw = new qb::io::test::FakeQuicBackend;
    Server                         server{std::unique_ptr<qb::io::quic::backend>(raw)};
    bool                           threw = false;

    Rig() {
        EXPECT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        event(qb::io::quic::backend_event::kind::connected, 0, "");
        server.poll();
        raw->reset_reports_close = false;
        Session::made = Session::alive = 0;
    }
    void
    event(qb::io::quic::backend_event::kind what, std::uint64_t stream_id, std::string_view bytes) {
        qb::io::quic::backend_event told;
        told.type          = what;
        told.connection_id = peer;
        told.stream_id     = stream_id;
        for (const char c : bytes)
            told.payload.push_back(static_cast<std::byte>(c));
        raw->queued_events.push_back(std::move(told));
    }
    template <typename Call>
    void
    calls(Call &&call) {
        try {
            call();
        } catch (...) {
            threw = true;
        }
        injection::countdown = -1;
    }
};

/// How many allocations the making of a server's first session asks for: the session's, its protocol's, its table's.
inline int
asked_by_a_making() {
    Rig rig;
    injection::asked = 0;
    static_cast<void>(rig.server.registerSession(peer, 0));
    return static_cast<int>(injection::asked);
}
} // namespace quic_close_alloc_unmade_test

/**
 * @test A stream whose session finds no memory is refused, whichever allocation of its making fails
 * @brief Huly QB-1382: the session's own, one its constructor makes, or its place in the registry -- the table's slots, its
 *        entry --, the session then made and let go. The stream is reset with code 1 and remembered as ended, what came for
 *        it is given back, and what comes after makes no second session. The next stream of the same read is served, and
 *        nothing leaves the drain.
 */
TEST(QuicCloseAlloc, AStreamWhoseSessionFindsNoMemoryIsRefused) {
    using namespace quic_close_alloc_unmade_test;
    using kind = qb::io::quic::backend_event::kind;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    qb::io::async::init();
    const int asked = asked_by_a_making();
    ASSERT_GE(asked, 3) << "the session, the table's slots, its entry";
    int unmade = 0, unplaced = 0;
    for (int nth = 0; nth < asked; ++nth) {
        SCOPED_TRACE("allocation " + std::to_string(nth) + " of " + std::to_string(asked));
        Rig rig;
        rig.server.nth = nth;
        rig.event(kind::datagram, 0, "arm");
        rig.event(kind::stream_data, 0, "one line in ");
        rig.event(kind::stream_data, 0, "two parts\n"); // the rest of the same line
        rig.event(kind::stream_data, 4, "another line\n");
        rig.calls([&] { rig.server.poll(); });
        ASSERT_TRUE(injection::fired) << "no allocation was refused: the case proves nothing";
        ++(Session::made == 1 ? unmade : unplaced); // the second stream's alone, or the first's as well
        EXPECT_EQ(rig.server.read, std::vector<std::string>{"another line"});
        EXPECT_FALSE(rig.threw) << "the refusal left the drain";
        EXPECT_EQ(rig.raw->reset_stream_calls, 1);
        EXPECT_EQ(rig.raw->reset_stream_id, 0u);
        EXPECT_EQ(rig.raw->reset_stream_code, 1u);
        EXPECT_EQ(rig.raw->extended_bytes, 35u) << "what came was not given back";
        EXPECT_TRUE(rig.server.__is_ended_stream__(peer, 0));
        EXPECT_EQ(rig.server.session_count(), 1u);
        EXPECT_EQ(Session::alive, 1) << "a session made and not registered was not let go";
    }
    EXPECT_GE(unmade, 1) << "no allocation of the session's was refused";
    EXPECT_EQ(unplaced, 2) << "the table's slots, then its entry";
}

/// @test A stream the application opens whose session finds no memory is reset, whichever allocation fails (Huly QB-1382)
TEST(QuicCloseAlloc, AStreamOpenedWhoseSessionFindsNoMemoryIsNotLeftOpen) {
    using namespace quic_close_alloc_unmade_test;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    qb::io::async::init();
    const int asked = asked_by_a_making();
    for (int nth = 0; nth < asked; ++nth) {
        SCOPED_TRACE("allocation " + std::to_string(nth) + " of " + std::to_string(asked));
        Rig rig;
        rig.raw->reset_reports_close = true;
        void const *session          = &rig;
        injection::fired             = false;
        injection::countdown         = nth;
        rig.calls([&] { session = rig.server.open_bidirectional_stream_session(peer); });
        ASSERT_TRUE(injection::fired) << "no allocation was refused: the case proves nothing";
        EXPECT_EQ(session, nullptr);
        EXPECT_FALSE(rig.threw);
        EXPECT_EQ(rig.raw->reset_stream_calls, 1) << "the stream opened stays open, its id known to nobody";
        EXPECT_FALSE(rig.server.__is_ended_stream__(peer, 0)) << "the stream closed and its mark stayed";
        EXPECT_EQ(rig.server.session_count(), 0u);
        EXPECT_EQ(Session::alive, 0) << "a session made and not registered was not let go";
    }
}
