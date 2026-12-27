/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/async/session-registry.cpp
 * @brief `io_handler`'s session registry: a broadcast sends once to each session its table holds, and a session whose
 *        destructor reaches its server is destroyed once (Huly QB-1284).
 *
 * The sessions here have no socket: what io_handler asks of one, a count of what the broadcasts sent it, and a
 * destructor that may reach its server -- as io's dispose() ends with the server told and a session's destructor runs
 * where the registry lets its last owner go. No engine, no event loop.
 *
 *  - A DESTRUCTOR THAT REACHES ITS SERVER. The table's erase destroyed the entry's value -- the session's last owner --
 *    before it unlinked the node: a destructor that broadcast, copied the sessions out of sessions() or looked itself
 *    up met its own shared_ptr half destroyed in a node still linked, took its use count from 0 to 1, and its release
 *    destroyed the session a second time (in 3.3.0 too; a member that owns memory freed twice, which AddressSanitizer
 *    reports and glibc aborts on). So did the table's clear() -- what a program that clears sessions() does, and the
 *    registry's destruction, where the broadcast's scratch vector was destroyed before the table. Each way is a case;
 *    each session must be destroyed once and the destructor's broadcast reach the sessions the table still holds.
 *  - A BROADCAST THROUGH THE INDEX. A broadcast that walks a sparse table lists its sessions' ids beside it, and the
 *    next ones read those: each session the table holds is sent to once, in the order the ids were listed. A
 *    successor registered under a departed session's id -- which may take its address: the allocator decides; glibc's
 *    gives the last block freed of a size back first, AddressSanitizer's holds it in quarantine, and each case prints
 *    what it got -- comes last and is sent to once, beside a session put in through sessions(). A destructor that
 *    registers a successor under its own id gets it registered. An extraction unlists its session too. The cases
 *    that go through the index hold that one is kept, through the file's door into the registry.
 *  - A REGISTRY COPIED OR MOVED, OR BEING DESTROYED. The index's places name one another: a copy carries the sessions
 *    and the cap and no index -- a copied index named the original's places, and the copy's broadcast read them freed
 *    --, and a move copies, as in 3.3.0, the source keeping its sessions and its index. A registry being destroyed registers no session: one a
 *    destructor registered there outlived the walk of the table and died after what it reached.
 *  - AN ALLOCATION THAT FAILS. Each allocation of a broadcast that lists, and of a registration while the index is
 *    kept, fails in turn (the replaced allocation functions below): one of the index's drops it, and each session the
 *    table holds is sent to once, then and at the next broadcast.
 *  - WHAT A PROGRAM THAT NEVER BROADCASTS PAYS. A registration and an erase allocate what they allocate on a table
 *    that never grew, after any burst, and the index costs one allocation a registration once a broadcast started it
 *    -- counted by the global allocation functions this binary replaces (tests/shared/qb_test_global_allocation.h);
 *    that case skips where a sanitizer's runtime defines every form.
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

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/async/io_handler.h>
#include <qb/uuid.h>

#include "qb_test_buried.h"            // a destroyed server's block, overwritten and kept: a read of it stops the case
#include "qb_test_global_allocation.h" // the twenty global allocation forms, replaced: admit() below counts each

// This binary's allocations, counted while `counting` is set; the one `fail_in` names fails (0: the next one, -1: none).
namespace session_registry_alloc {
std::atomic<bool>        counting{false};
std::atomic<std::size_t> made{0};
std::atomic<long>        fail_in{-1};
std::atomic<std::size_t> failed{0};
} // namespace session_registry_alloc

bool
qb::test::global_allocation::admit(std::size_t) noexcept {
    if (session_registry_alloc::counting.load(std::memory_order_relaxed))
        session_registry_alloc::made.fetch_add(1, std::memory_order_relaxed);
    const long left = session_registry_alloc::fail_in.load(std::memory_order_relaxed);
    if (left < 0)
        return true;
    session_registry_alloc::fail_in.store(left - 1, std::memory_order_relaxed);
    if (left > 0)
        return true;
    session_registry_alloc::failed.fetch_add(1, std::memory_order_relaxed);
    return false;
}

namespace qb::io::async {
/// The door this file reads a registry's index through, for each of its servers (the product declares it and never
/// defines it).
template <typename Server>
struct io_handler_test_peer {
    template <typename Handler>
    static bool
    kept(Handler const &h) {
        return h.__registry__._listed_kept;
    }
    template <typename Handler>
    static bool
    lists(Handler const &h, qb::uuid const &id) {
        return h.__registry__._listed.contains(id);
    }
    /// The order is whole: each place the index's own node, linked both ways, as many as the ids, the ends right; and
    /// an index not kept holds nothing.
    template <typename Handler>
    static bool
    order_whole(Handler const &h) {
        std::size_t n    = 0;
        auto const *prev = static_cast<decltype(h.__registry__._first)>(nullptr);
        for (auto const *at = h.__registry__._first; at; prev = at, at = at->next) {
            if (at->prev != prev)
                return false;
            const auto found = h.__registry__._listed.find(at->id);
            if (found == h.__registry__._listed.end() || &found->second != at || ++n > h.__registry__._listed.size())
                return false;
        }
        if (n != h.__registry__._listed.size() || h.__registry__._last != prev)
            return false;
        return h.__registry__._listed_kept || (h.__registry__._listed.empty() && h.__registry__._first == nullptr);
    }
};
} // namespace qb::io::async

namespace session_registry_test {

/// An id chosen by whoever makes the session -- as a derived session type may choose its own.
inline qb::uuid
chosen(std::uint32_t n) {
    std::array<qb::uuid::value_type, 16> bytes{};
    for (int i = 0; i < 4; ++i)
        bytes[static_cast<std::size_t>(15 - i)] = static_cast<qb::uuid::value_type>(n >> (8 * i));
    bytes[6] = 0x40;
    bytes[8] = 0x80;
    return qb::uuid{bytes};
}

// -----------------------------------------------------------------------------
// Sessions whose destructor reaches their server
// -----------------------------------------------------------------------------

struct ending_server;
struct ending_session;
using ending_handler = qb::io::async::io_handler<ending_server, ending_session>;

/// What the first destructor that runs after it is armed does, once.
enum class at_end { nothing, read_ids, stream, stream_if, copy_sessions, look_itself_up, register_successor };

/// What the sessions' destructors did: it outlives the server.
struct ledger {
    at_end                armed                 = at_end::nothing;
    std::size_t           destroyed             = 0;     ///< destructor bodies run
    std::size_t           sent                  = 0;     ///< what the armed destructor's broadcast delivered
    std::size_t           read                  = 0;     ///< what the armed destructor read of the registry
    bool                  register_at_end       = false; ///< every destructor of a session not itself late registers a late one
    std::size_t           registrations_per_end = 1;
    std::function<void()> on_send; ///< run once, by the first session a broadcast sends to after it is set
    std::function<void()> on_destroy;
    std::function<void()> on_extracted;
    std::size_t           sends          = 0; ///< every operand a broadcast gave a session
    std::size_t           late_made      = 0;
    std::size_t           late_refused   = 0;
    std::size_t           late_destroyed = 0; ///< late sessions destroyed: each broadcasts as it goes
    std::size_t           closed         = 0; ///< transports a refused registration closed
};

/// A session that tells its server of its end as its last act, as io's dispose() does, and owns a buffer, as a
/// session does: a second destruction frees it twice.
struct ending_session {
    using base_io_t = ending_session;
    struct transport_io_type {
        ledger *book = nullptr;
        void
        close() noexcept {
            if (book)
                ++book->closed;
        }
    };

    ending_session(ending_server &server, ledger &book, qb::uuid id = qb::generate_random_uuid(), bool late = false);
    ~ending_session();
    ending_session(ending_session const &)            = delete;
    ending_session &operator=(ending_session const &) = delete;

    bool late = false; ///< registered by another session's destructor

    transport_io_type &
    transport() noexcept {
        return _transport;
    }
    void
    start() noexcept {}
    [[nodiscard]] qb::uuid
    id() const noexcept {
        return _id;
    }
    void
    disconnect() {
        _handler.disconnected(_id);
    }
    void
    on(qb::io::async::event::extracted) {
        if (auto callback = std::exchange(_book.on_extracted, {}))
            callback();
    }
    template <typename T>
    ending_session &
    operator<<(T const &) {
        ++received;
        ++_book.sends;
        if (auto callback = std::exchange(_book.on_send, {}))
            callback();
        return *this;
    }

    std::size_t received = 0;

private:
    /// The registry, reached through its base: a session's destructor that runs in ~io_handler() finds the server's
    /// own part destroyed already.
    ending_handler   &_handler;
    ledger           &_book;
    transport_io_type _transport;
    qb::uuid          _id;
    std::vector<char> _buffer = std::vector<char>(64, 'b');

    [[nodiscard]] std::size_t received_by_the_others() const;
};

/// A server a case destroys with `delete`: its block is buried (tests/shared/qb_test_buried.h).
struct ending_server
    : public ending_handler
    , public qb::test::buried {};

inline ending_session::ending_session(ending_server &server, ledger &book, qb::uuid id, bool is_late)
    : late(is_late)
    , _handler(server)
    , _book(book)
    , _id(id) {}

inline std::size_t
ending_session::received_by_the_others() const {
    std::size_t sum = 0;
    for (auto const &[key, session] : _handler.sessions())
        if (key != _id)
            sum += session->received;
    return sum;
}

inline ending_session::~ending_session() {
    ++_book.destroyed;
    if (late) {
        ++_book.late_destroyed;
        _handler.stream('L');
    } else if (_book.register_at_end) {
        for (std::size_t i = 0; i < _book.registrations_per_end; ++i) {
            auto *made = _handler.registerSession(transport_io_type{&_book}, _book, qb::generate_random_uuid(), true);
            ++(made ? _book.late_made : _book.late_refused);
        }
    }
    switch (std::exchange(_book.armed, at_end::nothing)) {
        case at_end::nothing:
            break;
        case at_end::read_ids:
            for (auto const &[key, session] : _handler.sessions())
                _book.read += key == _id ? 1 : 0;
            break;
        case at_end::stream: {
            const auto before = received_by_the_others();
            _handler.stream('d');
            _book.sent = received_by_the_others() - before;
            break;
        }
        case at_end::stream_if: {
            const auto before = received_by_the_others();
            _handler.stream_if([](ending_session const &) { return true; }, 'd');
            _book.sent = received_by_the_others() - before;
            break;
        }
        case at_end::copy_sessions: {
            std::vector<std::shared_ptr<ending_session>> held;
            for (auto const &[key, session] : _handler.sessions())
                held.push_back(session);
            _book.read = held.size();
            break;
        }
        case at_end::look_itself_up:
            _book.read = _handler.session(_id) ? 1 : 0;
            break;
        case at_end::register_successor:
            _book.read = _handler.registerSession(transport_io_type{}, _book, _id) ? 1 : 0;
            break;
    }
    if (auto callback = std::exchange(_book.on_destroy, {}))
        callback();
}

/// Three sessions -- or a table grown to 4 096 and left with three, so that the broadcast below lists them --, sent
/// one broadcast, their counts reset.
inline std::vector<qb::uuid>
three(ending_server &server, ledger &book, bool sparse) {
    std::vector<qb::uuid> ids;
    const std::size_t     peak = sparse ? 4096 : 3;
    for (std::size_t i = 0; i < peak; ++i)
        ids.push_back(server.registerSession(ending_session::transport_io_type{}, book)->id());
    for (std::size_t i = 3; i < peak; ++i)
        server.unregisterSession(ids[i]);
    ids.resize(3);
    server.stream('w');
    EXPECT_EQ(qb::io::async::io_handler_test_peer<ending_server>::kept(server), sparse)
        << (sparse ? "no index after a broadcast that walked a sparse table: the case does not go through one"
                   : "an index beside a table that never grew");
    for (auto const &id : ids)
        server.session(id)->received = 0;
    book.destroyed = 0;
    return ids;
}

/// The session's end told to its server with the registry holding its last owner -- reached through a plain pointer,
/// as io's dispose() is: a shared_ptr held across the call would be the last owner, and the destructor would run after
/// the erase.
inline void
end_of(ending_server &server, qb::uuid const &id) {
    ending_session *const session = server.session(id).get();
    session->disconnect();
}

/// The first session ends with the registry holding its last owner: its destructor, armed, runs in the registry's erase.
inline void
expect_its_end_runs_once(at_end act, bool sparse, std::size_t sent, std::size_t read) {
    ledger        book;
    ending_server server;
    const auto    ids = three(server, book, sparse);
    book.armed        = act;
    end_of(server, ids[0]);
    EXPECT_EQ(book.destroyed, 1u) << "the session was destroyed " << book.destroyed << " times";
    EXPECT_EQ(book.sent, sent) << "what the destructor's broadcast delivered";
    EXPECT_EQ(book.read, read) << "what the destructor read of the registry";
    EXPECT_EQ(server.session_count(), 2u);
    server.stream('z');
    for (std::size_t i = 1; i < ids.size(); ++i)
        EXPECT_EQ(server.session(ids[i])->received, sent ? 2u : 1u) << "a session the table holds";
}

// -----------------------------------------------------------------------------
// Sessions that count, and record, what the broadcasts sent them
// -----------------------------------------------------------------------------

struct walk_server;

/// `pad` gives its block a size of its own: the allocator's free list for that size holds its blocks alone.
struct walk_session {
    using base_io_t = walk_session;
    struct transport_io_type {
        void
        close() noexcept {}
    };

    explicit walk_session(walk_server &server)
        : _server(server) {}
    walk_session(walk_server &server, qb::uuid id)
        : _server(server)
        , _id(id) {}

    transport_io_type &
    transport() noexcept {
        return _transport;
    }
    void
    start() noexcept {}
    [[nodiscard]] qb::uuid
    id() const noexcept {
        return _id;
    }
    void disconnect();
    template <typename T>
    walk_session &
    operator<<(T const &) noexcept {
        ++received;
        if (order)
            order->push_back(tag);
        return *this;
    }

    std::size_t                received = 0;
    int                        tag      = 0;
    std::vector<int>          *order    = nullptr;
    std::array<std::byte, 600> pad{};

private:
    walk_server      &_server;
    transport_io_type _transport;
    qb::uuid          _id = qb::generate_random_uuid();
};

struct walk_server : public qb::io::async::io_handler<walk_server, walk_session> {};

inline void
walk_session::disconnect() {
    static_cast<qb::io::async::io_handler<walk_server, walk_session> &>(_server).disconnected(_id);
}

/// `kept` sessions of chosen ids 1..kept and two drawn ones in a table grown to 4 096 slots through sessions() -- a
/// table a burst left, without the burst: the sessions' blocks the allocator holds are those of this case alone --,
/// one more registered and unregistered, then one broadcast, which lists them; their counts reset.
inline void
sparse(walk_server &server, std::uint32_t kept) {
    for (std::uint32_t n = 1; n <= kept; ++n)
        server.registerSession(walk_session::transport_io_type{}, chosen(n));
    server.registerSession(walk_session::transport_io_type{});
    server.registerSession(walk_session::transport_io_type{});
    server.sessions().rehash(4096);
    server.unregisterSession(server.registerSession(walk_session::transport_io_type{})->id());
    server.stream('0');
    for (auto const &[id, session] : server.sessions())
        session->received = 0;
}

/// The session of chosen id `n` unregistered and registered again under the same id. Whether the successor took its
/// predecessor's address is the allocator's choice: it is printed.
inline walk_session *
successor_of(walk_server &server, std::uint32_t n) {
    const auto before = reinterpret_cast<std::uintptr_t>(server.session(chosen(n)).get());
    server.unregisterSession(chosen(n));
    auto *after = server.registerSession(walk_session::transport_io_type{}, chosen(n));
    std::cout << "[  COUNT   ] the successor under id " << n << (reinterpret_cast<std::uintptr_t>(after) == before ? " took" : " did not take")
              << " its predecessor's address\n";
    return after;
}

/// The sessions the table holds that did not receive exactly one broadcast.
inline std::size_t
not_sent_once(walk_server &server) {
    std::size_t wrong = 0;
    for (auto const &[id, session] : server.sessions())
        wrong += session->received != 1 ? 1 : 0;
    return wrong;
}

// -----------------------------------------------------------------------------
// A registry with the registration hook
// -----------------------------------------------------------------------------

struct hooked_server;

/// What registerSession() asks of a session whose server has the on(Session&) hook: the registration, and the end a
/// hook that throws gives it.
struct hooked_session {
    using base_io_t = hooked_session;
    struct transport_io_type {
        int *closed = nullptr;
        void
        close() noexcept {
            if (closed)
                ++*closed;
        }
    };

    hooked_session(hooked_server &server, std::size_t &destroyed);
    ~hooked_session() {
        ++_destroyed;
    }
    hooked_session(hooked_session const &)            = delete;
    hooked_session &operator=(hooked_session const &) = delete;

    transport_io_type &
    transport() noexcept {
        return _transport;
    }
    void
    start() noexcept {}
    [[nodiscard]] qb::uuid
    id() const noexcept {
        return _id;
    }
    [[nodiscard]] int
    disconnection_reason() const noexcept {
        return ended;
    }
    void
    disconnect(int reason = 1) noexcept {
        ended = reason;
    }

    int ended = 0;

private:
    std::size_t      &_destroyed;
    transport_io_type _transport;
    qb::uuid          _id = qb::generate_random_uuid();
};

/// A registry whose registration hook, or the constructor of the session it makes, runs what a case asks, once.
struct hooked_server
    : public qb::io::async::io_handler<hooked_server, hooked_session>
    , public qb::test::buried {
    std::function<void()> hook;
    std::function<void()> on_made;

    void
    on(hooked_session &) {
        if (auto act = std::exchange(hook, {}))
            act();
    }
};

inline hooked_session::hooked_session(hooked_server &server, std::size_t &destroyed)
    : _destroyed(destroyed) {
    if (auto act = std::exchange(server.on_made, {}))
        act();
}

} // namespace session_registry_test

namespace session_registry_test {
using walk_door   = qb::io::async::io_handler_test_peer<walk_server>;
using ending_door = qb::io::async::io_handler_test_peer<ending_server>;
} // namespace session_registry_test

using session_registry_test::at_end;
using session_registry_test::expect_its_end_runs_once;

// =============================================================================
// A session's destructor may reach its server
// =============================================================================

// A session's destructor finds the registry WITHOUT the session: at the erase of one the others are there -- the six
// cases below --, at the registry's end and when the registry is emptied, none. A session destroyed while the table
// still held its owner would be found by its own destructor's broadcast, with a count of 0: copied, sent to, and
// destroyed a second time when the broadcast lets that copy go.
TEST(SessionRegistry, ADestructorThatReadsTheIdsDuringTheRegistrysEraseFindsItsOwnGone) {
    expect_its_end_runs_once(at_end::read_ids, false, 0, 0);
}

TEST(SessionRegistry, ADestructorThatBroadcastsDuringTheRegistrysEraseIsRunOnce) {
    expect_its_end_runs_once(at_end::stream, false, 2, 0);
}

TEST(SessionRegistry, ADestructorThatBroadcastsThroughTheIndexDuringTheRegistrysEraseIsRunOnce) {
    expect_its_end_runs_once(at_end::stream, true, 2, 0);
}

TEST(SessionRegistry, ADestructorThatBroadcastsToASelectionDuringTheRegistrysEraseIsRunOnce) {
    expect_its_end_runs_once(at_end::stream_if, false, 2, 0);
}

TEST(SessionRegistry, ADestructorThatCopiesTheSessionsOutDuringTheRegistrysEraseIsRunOnce) {
    expect_its_end_runs_once(at_end::copy_sessions, false, 0, 2);
}

TEST(SessionRegistry, ADestructorThatLooksItselfUpDuringTheRegistrysEraseIsRunOnce) {
    expect_its_end_runs_once(at_end::look_itself_up, false, 0, 0);
}

TEST(SessionRegistry, ADestructorMayDestroyItsServerDuringTheRegistrysErase) {
    session_registry_test::ledger book;
    auto                          server = std::make_unique<session_registry_test::ending_server>();
    const auto                    ids    = session_registry_test::three(*server, book, true);
    book.on_destroy                      = [&] {
        delete server.release();
    };

    server->unregisterSession(ids[0]);
    EXPECT_EQ(server, nullptr);
    EXPECT_EQ(book.destroyed, 3u);
}

TEST(SessionRegistry, ALastBroadcastSnapshotOwnerMayDestroyItsServer) {
    session_registry_test::ledger book;
    auto                          server = std::make_unique<session_registry_test::ending_server>();
    const auto                    id     = server->registerSession(session_registry_test::ending_session::transport_io_type{}, book)->id();
    book.on_send                         = [&] {
        server->sessions().erase(id);
    };
    book.on_destroy = [&] {
        delete server.release();
    };

    server->stream('x');
    EXPECT_EQ(server, nullptr);
    EXPECT_EQ(book.destroyed, 1u);
    EXPECT_TRUE(qb::test::buried_intact()) << "the broadcast wrote to its registry after a session's destructor ended it";
}

// A broadcast holds an owner of every session it started with. A session's operator<<, or the selection's predicate,
// that ends the server ends the broadcast with it -- stream() and stream_if() alike: the session being served is
// served whole -- the predicate's answer acted on, every operand given --, and no session after it is asked the
// predicate or given anything. Nothing of the registry is read or written afterwards; the owners are let go.
TEST(SessionRegistry, ABroadcastGivesNothingToAnotherSessionOnceItsServerEndedUnderIt) {
    enum class by { an_operand_of_stream, the_first_of_two_operands, an_operand_of_stream_if, the_predicate };
    for (const by how : {by::an_operand_of_stream, by::the_first_of_two_operands, by::an_operand_of_stream_if, by::the_predicate}) {
        SCOPED_TRACE(testing::Message() << "case " << static_cast<int>(how));
        session_registry_test::ledger book;
        auto                          server = std::make_unique<session_registry_test::ending_server>();
        session_registry_test::three(*server, book, false);
        book.sends          = 0;
        std::size_t asked   = 0; // sessions the predicate was asked about
        const auto  release = [&] {
            delete server.release();
        };
        if (how == by::the_predicate) {
            server->stream_if(
                [&](session_registry_test::ending_session const &) {
                    if (++asked == 1)
                        release();
                    return true;
                },
                'x');
        } else {
            book.on_send = release;
            if (how == by::an_operand_of_stream)
                server->stream('x');
            else if (how == by::the_first_of_two_operands)
                server->stream('x', 'y');
            else
                server->stream_if(
                    [&](session_registry_test::ending_session const &) {
                        ++asked;
                        return true;
                    },
                    'x');
        }
        EXPECT_EQ(server, nullptr);
        EXPECT_EQ(book.sends, how == by::the_first_of_two_operands ? 2u : 1u)
            << "operands given: the session being served, whole, and no other";
        if (how == by::the_predicate || how == by::an_operand_of_stream_if) {
            EXPECT_EQ(asked, 1u) << "the predicate was asked about a session after the server ended";
        }
        EXPECT_EQ(book.destroyed, 3u);
        EXPECT_TRUE(qb::test::buried_intact()) << "the broadcast wrote to a registry that had ended";
    }
}

// The same for a broadcast made under another -- from a session's operator<< --, when the server ends under the inner
// one: neither gives anything to another session.
TEST(SessionRegistry, ABroadcastUnderAnotherGivesNothingToAnotherSessionOnceItsServerEnded) {
    for (const bool a_selection : {false, true}) {
        SCOPED_TRACE(a_selection ? "stream_if under stream_if" : "stream under stream");
        session_registry_test::ledger book;
        auto                          server = std::make_unique<session_registry_test::ending_server>();
        session_registry_test::three(*server, book, false);
        book.sends           = 0;
        std::size_t asked    = 0;
        const auto  everyone = [&](session_registry_test::ending_session const &) {
            ++asked;
            return true;
        };
        book.on_send = [&] {     // the first session the outer broadcast sends to: a broadcast under it
            book.on_send = [&] { // whose first session ends the server
                delete server.release();
            };
            if (a_selection)
                server->stream_if(everyone, 'n');
            else
                server->stream('n');
        };
        if (a_selection)
            server->stream_if(everyone, 'x');
        else
            server->stream('x');
        EXPECT_EQ(server, nullptr);
        EXPECT_EQ(book.sends, 2u) << "one by the outer broadcast and one by the inner: the two sessions being served";
        if (a_selection) {
            EXPECT_EQ(asked, 2u) << "a predicate was asked about a session after the server ended";
        }
        EXPECT_EQ(book.destroyed, 3u);
        EXPECT_TRUE(qb::test::buried_intact()) << "a broadcast wrote to a registry that had ended";
    }
}

// A broadcast made under another -- from a session's operator<< here -- snapshots into a block of its own. The outer
// one's block holds its owners until its end, and among them the last owner of a session that left: overwritten by the
// inner broadcast, that owner was never let go, and the outer one sent to whatever the inner one had put in its place.
TEST(SessionRegistry, ABroadcastUnderAnotherTakesABlockOfItsOwn) {
    for (const bool a_selection : {false, true}) {
        session_registry_test::ledger        book;
        session_registry_test::ending_server server;
        session_registry_test::three(server, book, false);
        std::vector<qb::uuid> order; // the order the outer broadcast walks: the table's
        for (auto const &[id, session] : server.sessions())
            order.push_back(id);
        ASSERT_EQ(order.size(), 3u);
        book.sends   = 0;
        book.on_send = [&] {
            server.sessions().erase(order[1]); // the next one the outer broadcast sends to leaves: its block holds the last owner
            if (a_selection)                   // and a broadcast under it, to the two that stay
                server.stream_if([](session_registry_test::ending_session const &) { return true; }, 'n');
            else
                server.stream('n');
        };
        if (a_selection)
            server.stream_if([](session_registry_test::ending_session const &) { return true; }, 'x');
        else
            server.stream('x');
        EXPECT_EQ(book.destroyed, 1u) << "the session that left under the outer broadcast was let go " << book.destroyed << " times";
        EXPECT_EQ(book.sends, 5u) << "three by the outer broadcast, the one that left among them, and two by the inner one";
        ASSERT_EQ(server.session_count(), 2u);
        EXPECT_EQ(server.session(order[0])->received, 2u);
        EXPECT_EQ(server.session(order[2])->received, 2u);
    }
}

// The registry keeps the block a broadcast built its owners in: the next broadcast allocates nothing. One that took
// itself for a broadcast under another -- the registry still holding the mark of the one before -- allocated a block
// of its own each time.
TEST(SessionRegistry, ABroadcastAfterAnotherAllocatesNothing) {
    if (!qb::test::global_allocation::replaced)
        GTEST_SKIP() << "this sanitizer's runtime defines every global allocation form: none is replaced, none counted";
    session_registry_test::ledger        book;
    session_registry_test::ending_server server;
    session_registry_test::three(server, book, false);
    for (const bool a_selection : {false, true}) {
        session_registry_alloc::made     = 0;
        session_registry_alloc::counting = true;
        if (a_selection)
            server.stream_if([](session_registry_test::ending_session const &) { return true; }, 'y');
        else
            server.stream('y');
        session_registry_alloc::counting = false;
        EXPECT_EQ(session_registry_alloc::made.load(), 0u) << "a broadcast after another allocated (a selection: " << a_selection << ")";
    }
}

// A session whose operator<< throws under a broadcast: the exception goes on to the broadcast's caller, and the
// broadcast lets go the owners it had taken, as it does at its end. None is left built in the registry's block -- a
// session would never be destroyed --, and the next broadcast is the registry's own again.
TEST(SessionRegistry, ASessionThatThrowsUnderABroadcastLeavesNoOwnerBehind) {
    for (const bool selected : {false, true}) {
        session_registry_test::ledger book;
        {
            session_registry_test::ending_server server;
            const auto                           ids = session_registry_test::three(server, book, false);
            book.on_send                             = [] {
                throw std::runtime_error("the session throws");
            };
            if (selected)
                EXPECT_THROW(server.stream_if([](session_registry_test::ending_session const &) { return true; }, 'x'), std::runtime_error);
            else
                EXPECT_THROW(server.stream('x'), std::runtime_error);
            for (auto const &id : ids)
                EXPECT_EQ(server.session(id).use_count(), 2) << "the table's owner and this one: the broadcast kept one";
            book.sends = 0;
            server.stream('y');
            EXPECT_EQ(book.sends, 3u);
            for (auto const &id : ids)
                EXPECT_EQ(server.session(id).use_count(), 2);
        }
        EXPECT_EQ(book.destroyed, 3u) << "a session the broadcast still owned outlived its server";
    }
}

// The broadcast's walk skips the test for a sparse table up to 1 024 slots, where no table is sparse. The first table
// size above the bound is still listed when it is sparse, and a table at the bound is not.
TEST(SessionRegistry, ATableJustOverTheBoundIsListedWhenItIsSparse) {
    using tio = session_registry_test::ending_session::transport_io_type;
    session_registry_test::ledger        book;
    session_registry_test::ending_server over;
    over.sessions().rehash(1025);
    ASSERT_GT(over.sessions().bucket_count(), 64u * 3 + 1024) << "the first size above the bound is not sparse with three sessions";
    session_registry_test::ending_server at;
    at.sessions().rehash(1024);
    ASSERT_LE(at.sessions().bucket_count(), 1024u);
    for (int i = 0; i < 3; ++i) {
        ASSERT_NE(over.registerSession(tio{}, book), nullptr);
        ASSERT_NE(at.registerSession(tio{}, book), nullptr);
    }
    over.stream('w');
    at.stream('w');
    EXPECT_TRUE(session_registry_test::ending_door::kept(over))
        << "a sparse table of " << over.sessions().bucket_count() << " slots was not listed";
    EXPECT_FALSE(session_registry_test::ending_door::kept(at)) << "a table of " << at.sessions().bucket_count() << " slots was listed";
    over.stream('x');
    EXPECT_EQ(book.sends, 3u * 2 + 3u);
}

// registerSession() runs the server's on(Session&) hook and then looks the session up in the table: a hook that ends
// the server leaves it nothing to read, and the registration reports no session -- the one it made dies as it returns.
// Asked of the registry directly, so that the answer is read: under qb's own server the acceptor drops it.
TEST(SessionRegistry, ARegistrationHookMayDestroyItsServer) {
    using tio = session_registry_test::hooked_session::transport_io_type;
    for (const bool then_throws : {false, true}) {
        std::size_t destroyed = 0;
        auto        server    = std::make_unique<session_registry_test::hooked_server>();
        ASSERT_NE(server->registerSession(tio{}, destroyed), nullptr);
        server->hook = [&] {
            delete server.release();
            if (then_throws)
                throw std::runtime_error("the hook throws after it ended its server");
        };
        session_registry_test::hooked_session *registered = nullptr;
        EXPECT_NO_THROW(registered = server->registerSession(tio{}, destroyed));
        EXPECT_EQ(registered, nullptr) << "a session reported registered in a registry its hook ended";
        EXPECT_EQ(server, nullptr);
        EXPECT_EQ(destroyed, 2u);
        EXPECT_TRUE(qb::test::buried_intact());
    }
}

// registerSession() constructs the session with the server it is for, and put it in the table next: a constructor that
// ends that server left it a destroyed table to write (3.3.0 too). The registration reports no session, runs no hook,
// and leaves the transport it was given to the caller -- it may be the server's own --, not closed: `closed` counts. A
// constructor that throws after it ended the server is heard by the caller, as one that throws in a live server is.
TEST(SessionRegistry, ASessionsConstructorMayDestroyItsServer) {
    for (const bool then_throws : {false, true}) {
        SCOPED_TRACE(then_throws ? "and throws" : "and returns");
        std::size_t destroyed = 0;
        int         closed    = 0;
        int         hooks     = 0;
        auto        server    = std::make_unique<session_registry_test::hooked_server>();
        ASSERT_NE(server->registerSession({}, destroyed), nullptr);
        server->hook = [&] {
            ++hooks;
        };
        server->on_made = [&] {
            delete server.release();
            if (then_throws)
                throw std::runtime_error("the constructor throws after it ended its server");
        };
        session_registry_test::hooked_session *registered = nullptr;
        bool                                   thrown     = false;
        try {
            registered = server->registerSession({&closed}, destroyed);
        } catch (std::runtime_error const &) {
            thrown = true;
        }
        EXPECT_EQ(registered, nullptr) << "a session reported registered in a registry its constructor ended";
        EXPECT_EQ(server, nullptr);
        EXPECT_EQ(thrown, then_throws);
        EXPECT_EQ(destroyed, then_throws ? 1u : 2u);
        EXPECT_EQ(closed, 0) << "the caller's transport was touched after the server's end";
        EXPECT_EQ(hooks, 0);
        EXPECT_TRUE(qb::test::buried_intact());
    }
}

// extractSession() runs the session's on(event::extracted) and then looked the session up again in the registry's table:
// a hook that ends its server left it a destroyed table to read. The extraction reports no transport then -- the
// registry it was asked of is gone --, and the session, which the extraction alone still holds, dies as it returns.
TEST(SessionRegistry, AnExtractedHookMayDestroyItsServer) {
    for (bool sparse : {false, true}) {
        session_registry_test::ledger book;
        auto                          server = std::make_unique<session_registry_test::ending_server>();
        const auto                    ids    = session_registry_test::three(*server, book, sparse);
        book.on_extracted                    = [&] {
            delete server.release();
        };

        const auto taken = server->extractSession(ids[0]);
        EXPECT_EQ(server, nullptr);
        EXPECT_FALSE(taken.second) << "a transport extracted from a registry its session's hook ended";
        EXPECT_EQ(book.destroyed, 3u) << "the two sessions the server held, and the one being extracted";
    }
}

// The assignment lets the old sessions go outside the registry's table and then forgot the index a broadcast of theirs
// may have listed: an old session's destructor that ends the registry being assigned left that a destroyed registry to
// write. The other old sessions are destroyed all the same, each once; the source keeps its own.
TEST(SessionRegistry, AnOldSessionsDestructorMayDestroyTheRegistryBeingAssigned) {
    using tio = session_registry_test::ending_session::transport_io_type;
    session_registry_test::ledger        book;
    session_registry_test::ending_server source;
    for (int i = 0; i < 3; ++i)
        ASSERT_NE(source.registerSession(tio{}, book), nullptr);
    auto target = std::make_unique<session_registry_test::ending_server>();
    for (int i = 0; i < 8; ++i)
        ASSERT_NE(target->registerSession(tio{}, book), nullptr);
    book.destroyed  = 0;
    book.on_destroy = [&] {
        delete target.release();
    };

    static_cast<session_registry_test::ending_handler &>(*target) = source;
    EXPECT_EQ(target, nullptr);
    EXPECT_EQ(book.destroyed, 8u) << "the assignment destroyed " << book.destroyed << " sessions of the 8 it replaced";
    EXPECT_EQ(source.session_count(), 3u);
    source.stream('x');
    for (auto const &[id, session] : source.sessions())
        EXPECT_EQ(session->received, 1u);
}

// clear_sessions() lets the old sessions go the same way, and forgot the index next: an old session's destructor that
// ends the server left that a destroyed registry to write. The other old sessions are destroyed all the same, each once.
TEST(SessionRegistry, AnOldSessionsDestructorMayDestroyTheRegistryBeingCleared) {
    for (const bool sparse : {false, true}) {
        SCOPED_TRACE(sparse ? "through the index" : "the table walked");
        session_registry_test::ledger book;
        auto                          server = std::make_unique<session_registry_test::ending_server>();
        session_registry_test::three(*server, book, sparse);
        book.on_destroy = [&] {
            delete server.release();
        };

        server->clear_sessions();
        EXPECT_EQ(server, nullptr);
        EXPECT_EQ(book.destroyed, 3u) << "a session destroyed twice, or not at all";
        EXPECT_TRUE(qb::test::buried_intact()) << "the registry was written after its server's end";
    }
}

TEST(SessionRegistry, AClearedRegistryKeepsSessionsRegisteredByTheOldDestructors) {
    session_registry_test::ledger        book;
    session_registry_test::ending_server server;
    session_registry_test::three(server, book, false);
    book.register_at_end       = true;
    book.registrations_per_end = 2;

    server.clear_sessions();
    EXPECT_EQ(book.destroyed, 3u);
    EXPECT_EQ(book.late_made, 6u);
    EXPECT_EQ(book.late_refused, 0u);
    EXPECT_EQ(server.session_count(), 6u);
}

// A program that takes its sessions out through sessions() -- the readme's handler of a KillEvent clears it after
// disconnect() --, all at once or one: the destructor that runs there meets the table without its own session.
TEST(SessionRegistry, ADestructorThatBroadcastsWhileSessionsIsClearedIsRunOnce) {
    session_registry_test::ledger        book;
    session_registry_test::ending_server server;
    session_registry_test::three(server, book, false);
    book.armed = at_end::stream;
    server.sessions().clear();
    EXPECT_EQ(book.destroyed, 3u) << "a session destroyed twice, or not at all";
    EXPECT_EQ(book.sent, 2u) << "the destructor's broadcast";
}

TEST(SessionRegistry, ADestructorThatBroadcastsWhileSessionsErasesItIsRunOnce) {
    for (bool sparse : {false, true}) {
        session_registry_test::ledger        book;
        session_registry_test::ending_server server;
        const auto                           ids = session_registry_test::three(server, book, sparse);
        book.armed                               = at_end::stream;
        server.sessions().erase(ids[0]);
        EXPECT_EQ(book.destroyed, 1u) << (sparse ? "through the index" : "the table walked");
        EXPECT_EQ(book.sent, 2u) << (sparse ? "through the index" : "the table walked");
    }
}

// The registry destroyed with its sessions: they are let go first, while all a destructor of theirs may reach of the
// registry lives -- the broadcast's scratch vector was destroyed before the table, and a destructor that broadcast
// wrote into it -- and outside its table: a destructor of theirs finds the registry with no session, whatever it asks.
TEST(SessionRegistry, ADestructorAtItsServersEndFindsNoSessionAndIsRunOnce) {
    for (const at_end act : {at_end::stream, at_end::stream_if, at_end::copy_sessions, at_end::read_ids, at_end::look_itself_up})
        for (bool sparse : {false, true}) {
            SCOPED_TRACE(testing::Message() << "act " << static_cast<int>(act) << (sparse ? ", through the index" : ", the table walked"));
            session_registry_test::ledger book;
            {
                session_registry_test::ending_server server;
                session_registry_test::three(server, book, sparse);
                book.armed = act;
            }
            EXPECT_EQ(book.destroyed, 3u) << "a session destroyed twice, or not at all";
            EXPECT_EQ(book.sent, 0u) << "the destructor's broadcast reached a session of a registry that is ending";
            EXPECT_EQ(book.read, 0u) << "the destructor read a session of a registry that is ending";
        }
}

// The same for a registry that ends with ONE session: the session leaves the table as in an erase, and finds none --
// in the registry's end itself, while the index lives: through a table a burst left sparse, a session let go later,
// with the table, would walk an index destroyed before it.
TEST(SessionRegistry, TheOneSessionOfARegistryThatEndsFindsNoSessionAndIsRunOnce) {
    for (const at_end act : {at_end::stream, at_end::stream_if, at_end::copy_sessions, at_end::read_ids, at_end::look_itself_up})
        for (bool sparse : {false, true}) {
            SCOPED_TRACE(testing::Message() << "act " << static_cast<int>(act) << (sparse ? ", through the index" : ", the table walked"));
            session_registry_test::ledger book;
            {
                session_registry_test::ending_server server;
                std::vector<qb::uuid>                ids;
                for (std::size_t i = 0; i < (sparse ? 4096u : 1u); ++i)
                    ids.push_back(server.registerSession(session_registry_test::ending_session::transport_io_type{}, book)->id());
                for (std::size_t i = 1; i < ids.size(); ++i)
                    server.unregisterSession(ids[i]);
                server.stream('w');
                ASSERT_EQ(qb::io::async::io_handler_test_peer<session_registry_test::ending_server>::kept(server), sparse);
                ASSERT_EQ(server.session_count(), 1u);
                book.destroyed = 0;
                book.armed     = act;
            }
            EXPECT_EQ(book.destroyed, 1u) << "the session destroyed twice, or not at all";
            EXPECT_EQ(book.sent, 0u);
            EXPECT_EQ(book.read, 0u) << "the destructor read a session of a registry that is ending: itself";
        }
}

// A registry that ends with exactly TWO sessions: its table is taken out as for three, and the destructor of neither
// finds the other -- two is the boundary of the way a lone session is let go.
TEST(SessionRegistry, NeitherSessionOfARegistryThatEndsWithTwoFindsTheOther) {
    for (const at_end act : {at_end::stream, at_end::stream_if, at_end::copy_sessions, at_end::read_ids, at_end::look_itself_up}) {
        SCOPED_TRACE(testing::Message() << "act " << static_cast<int>(act));
        session_registry_test::ledger book;
        {
            session_registry_test::ending_server server;
            for (int i = 0; i < 2; ++i)
                ASSERT_NE(server.registerSession(session_registry_test::ending_session::transport_io_type{}, book), nullptr);
            book.armed = act;
        }
        EXPECT_EQ(book.destroyed, 2u) << "a session destroyed twice, or not at all";
        EXPECT_EQ(book.sent, 0u) << "the destructor's broadcast reached the other session";
        EXPECT_EQ(book.read, 0u) << "the destructor found the other session";
    }
}

// Sessions put into the registry while it ends -- by the destructor of one it lets go, through sessions() or an
// assignment --: let go as the others, while all of the registry lives, and their own destructors find no session.
// Red before: they died with the table, after the broadcast's block was freed and the index destroyed, and their
// broadcast wrote the freed block (or read the destroyed index, through a sparse table).
TEST(SessionRegistry, ASessionPutInWhileTheRegistryEndsIsLetGoWithTheOthers) {
    for (const bool by_assignment : {false, true})
        for (const bool sparse : {false, true}) {
            SCOPED_TRACE(testing::Message() << (by_assignment ? "an assignment" : "sessions()")
                                            << (sparse ? ", through the index" : ", the table walked"));
            session_registry_test::ledger book;
            {
                // made before the end, put in the table during it: each broadcasts as it dies
                std::vector<std::shared_ptr<session_registry_test::ending_session>> late;
                session_registry_test::ending_server                                server;
                std::vector<qb::uuid>                                               ids;
                for (std::size_t i = 0; i < (sparse ? 4096u : 1u); ++i)
                    ids.push_back(server.registerSession(session_registry_test::ending_session::transport_io_type{}, book)->id());
                for (std::size_t i = 1; i < ids.size(); ++i)
                    server.unregisterSession(ids[i]);
                server.stream('w');
                ASSERT_EQ(qb::io::async::io_handler_test_peer<session_registry_test::ending_server>::kept(server), sparse);
                ASSERT_EQ(server.session_count(), 1u);
                for (int i = 0; i < 2; ++i)
                    late.push_back(std::make_shared<session_registry_test::ending_session>(server, book, qb::generate_random_uuid(), true));
                book.destroyed  = 0;
                book.sends      = 0;
                book.on_destroy = [&] { // the one session's destructor, at its server's end
                    if (by_assignment) {
                        session_registry_test::ending_server incoming;
                        for (auto &session : late)
                            incoming.sessions().emplace(session->id(), session);
                        static_cast<session_registry_test::ending_handler &>(server) = incoming;
                    } else
                        for (auto &session : late)
                            server.sessions().emplace(session->id(), session);
                    late.clear();
                };
            }
            EXPECT_EQ(book.destroyed, 3u) << "a session destroyed twice, or not at all";
            EXPECT_EQ(book.late_destroyed, 2u);
            EXPECT_EQ(book.sends, 0u) << "the broadcast of a session put in at the end reached a session";
        }
}

// The registry emptied by clear_sessions(): the same -- its sessions die outside its table, and find it with none.
TEST(SessionRegistry, ADestructorWhileTheRegistryIsEmptiedFindsNoSessionAndIsRunOnce) {
    for (const at_end act : {at_end::stream, at_end::stream_if, at_end::copy_sessions, at_end::read_ids, at_end::look_itself_up})
        for (bool sparse : {false, true}) {
            SCOPED_TRACE(testing::Message() << "act " << static_cast<int>(act) << (sparse ? ", through the index" : ", the table walked"));
            session_registry_test::ledger        book;
            session_registry_test::ending_server server;
            session_registry_test::three(server, book, sparse);
            book.armed = act;
            server.clear_sessions();
            EXPECT_EQ(book.destroyed, 3u) << "a session destroyed twice, or not at all";
            EXPECT_EQ(book.sent, 0u) << "the destructor's broadcast reached a session of a registry being emptied";
            EXPECT_EQ(book.read, 0u) << "the destructor read a session of a registry being emptied";
            EXPECT_EQ(server.session_count(), 0u);
        }
}

// The program clears sessions() itself, and a session's destructor that runs in that walk ends its server: the registry
// ends while a clear() walks its table's array, which is the walk's. The registry lets the sessions the table still
// holds go through the table (`detail::let_sessions_go_under_a_walk`), and each dies once.
TEST(SessionRegistry, ADestructorMayDestroyItsServerWhileSessionsIsCleared) {
    for (bool sparse : {false, true}) {
        SCOPED_TRACE(sparse ? "through the index" : "the table walked");
        session_registry_test::ledger book;
        auto                          server = std::make_unique<session_registry_test::ending_server>();
        session_registry_test::three(*server, book, sparse);
        book.on_destroy = [&] {
            delete server.release();
        };

        server->sessions().clear();
        EXPECT_EQ(server, nullptr);
        EXPECT_EQ(book.destroyed, 3u) << "the sessions of a registry that ended under the walk of its table";
        EXPECT_TRUE(qb::test::buried_intact()) << "the walk wrote to a registry a session's destructor ended";
    }
}

// The registry's erase unlists the session before the table erases it: a destructor that runs there and registers a
// successor under its own id gets it registered and listed, and the next broadcast reaches it once, through the index
// when there is one -- allocating nothing, where a broadcast that missed it would walk the table and list it again.
TEST(SessionRegistry, ADestructorMayRegisterItsSuccessorUnderItsOwnId) {
    for (bool sparse : {false, true}) {
        session_registry_test::ledger        book;
        session_registry_test::ending_server server;
        const auto                           ids = session_registry_test::three(server, book, sparse);
        book.armed                               = at_end::register_successor;
        session_registry_test::end_of(server, ids[0]);
        EXPECT_EQ(book.destroyed, 1u) << (sparse ? "through the index" : "the table walked");
        EXPECT_EQ(book.read, 1u) << "the successor was refused";
        auto successor = server.session(ids[0]);
        ASSERT_NE(successor, nullptr);
        session_registry_alloc::made     = 0;
        session_registry_alloc::counting = true;
        server.stream('s');
        session_registry_alloc::counting = false;
        EXPECT_EQ(successor->received, 1u);
        EXPECT_EQ(server.session_count(), 3u);
        if (qb::test::global_allocation::replaced) { // where the allocations are counted
            EXPECT_EQ(session_registry_alloc::made.load(), 0u) << "the next broadcast listed the sessions again";
        }
    }
}

// A destructor that runs in the registry's erase may change the table under it: take another session out, or register
// sessions until the table grows. The erase is over by then: each session is destroyed once, and the next broadcast
// reaches once each session the table holds.
TEST(SessionRegistry, ADestructorMayTakeAnotherSessionOutOrRegisterUntilTheTableGrows) {
    using tio = session_registry_test::ending_session::transport_io_type;
    for (const bool grows : {false, true})
        for (const bool sparse : {false, true}) {
            SCOPED_TRACE(testing::Message() << (grows ? "registers" : "takes another out")
                                            << (sparse ? ", through the index" : ", the table walked"));
            session_registry_test::ledger        book;
            session_registry_test::ending_server server;
            const auto                           ids   = session_registry_test::three(server, book, sparse);
            const std::size_t                    slots = server.sessions().bucket_count();
            book.on_destroy                            = [&] {
                if (!grows) {
                    server.unregisterSession(ids[1]);
                    return;
                }
                while (server.sessions().bucket_count() == slots)
                    ASSERT_NE(server.registerSession(tio{}, book), nullptr);
            };
            server.unregisterSession(ids[0]);
            EXPECT_EQ(book.destroyed, grows ? 1u : 2u);
            EXPECT_FALSE(server.sessions().contains(ids[0]));
            EXPECT_EQ(server.sessions().contains(ids[1]), grows);
            EXPECT_TRUE(server.sessions().contains(ids[2]));
            book.sends = 0;
            server.stream('z');
            EXPECT_EQ(book.sends, server.session_count());
            for (auto const &[id, session] : server.sessions())
                EXPECT_EQ(session->received, 1u);
            EXPECT_TRUE(session_registry_test::ending_door::order_whole(server));
        }
}

// =============================================================================
// A broadcast through the index
// =============================================================================

// A successor under a departed session's id beside a session put in through sessions(): each session the table holds
// is sent to once.
TEST(SessionRegistry, ASuccessorUnderADepartedSessionsIdAndASessionPutInAreEachSentToOnce) {
    session_registry_test::walk_server server;
    session_registry_test::sparse(server, 3);
    auto *successor = session_registry_test::successor_of(server, 2);
    ASSERT_NE(successor, nullptr);
    auto extra = std::make_shared<session_registry_test::walk_session>(server);
    server.sessions().emplace(extra->id(), extra);
    server.stream('x');
    EXPECT_EQ(successor->received, 1u) << "the successor";
    EXPECT_EQ(extra->received, 1u) << "the session put in through sessions()";
    EXPECT_EQ(session_registry_test::not_sent_once(server), 0u);
}

TEST(SessionRegistry, ASuccessorUnderADepartedSessionsIdIsSentToOnce) {
    session_registry_test::walk_server server;
    session_registry_test::sparse(server, 3);
    ASSERT_NE(session_registry_test::successor_of(server, 2), nullptr);
    server.stream('x');
    EXPECT_EQ(session_registry_test::not_sent_once(server), 0u);
}

TEST(SessionRegistry, TwoSuccessorsAndTwoSessionsPutInAreEachSentToOnce) {
    session_registry_test::walk_server server;
    session_registry_test::sparse(server, 4);
    ASSERT_NE(session_registry_test::successor_of(server, 2), nullptr);
    ASSERT_NE(session_registry_test::successor_of(server, 3), nullptr);
    for (int i = 0; i < 2; ++i) {
        auto extra = std::make_shared<session_registry_test::walk_session>(server);
        server.sessions().emplace(extra->id(), extra);
    }
    server.stream('x');
    EXPECT_EQ(session_registry_test::not_sent_once(server), 0u);
}

// The order a broadcast through the index sends in: the ids the walk that started it listed, then the sessions in the
// order they came; a successor under a departed session's id comes last.
TEST(SessionRegistry, ABroadcastThroughTheIndexSendsInTheOrderTheSessionsCame) {
    session_registry_test::walk_server server;
    session_registry_test::sparse(server, 0); // two drawn sessions, listed by the broadcast that read the table
    std::vector<int> order;
    for (auto const &[id, session] : server.sessions())
        session->order = &order;
    for (std::uint32_t n = 1; n <= 4; ++n) {
        auto *session  = server.registerSession(session_registry_test::walk_session::transport_io_type{}, session_registry_test::chosen(n));
        session->tag   = static_cast<int>(n);
        session->order = &order;
    }
    server.unregisterSession(session_registry_test::chosen(2));
    auto *successor  = server.registerSession(session_registry_test::walk_session::transport_io_type{}, session_registry_test::chosen(2));
    successor->tag   = 20;
    successor->order = &order;
    server.stream('y');
    ASSERT_EQ(order.size(), 6u);
    EXPECT_EQ(std::vector<int>(order.begin() + 2, order.end()), (std::vector<int>{1, 3, 4, 20}))
        << "the order a broadcast through the index sends in";
}

// The index is read for as long as it is kept: sessions that came back fill the table past the point where it is
// sparse, and until they fill it enough for the index to be dropped a broadcast still sends in the index's order --
// the ids its first walk met, then the order the sessions came --, never in the table's.
TEST(SessionRegistry, ABroadcastReadsTheIndexForAsLongAsItIsKept) {
    using session_registry_test::walk_door;
    session_registry_test::walk_server server;
    session_registry_test::sparse(server, 0); // two drawn sessions, listed by the broadcast that read the table
    ASSERT_TRUE(walk_door::kept(server));
    std::vector<int> order;
    for (auto const &[id, session] : server.sessions())
        session->order = &order;
    const std::size_t slots = server.sessions().bucket_count();
    const auto        many  = static_cast<std::uint32_t>((slots - 1024) / 64 + 8); // no longer sparse with these
    ASSERT_GT(slots, 16 * (std::size_t{many} + 2) + 1024) << "the table would be dense: the index is dropped, the case proves nothing";
    std::vector<int> came;
    for (std::uint32_t n = 1; n <= many; ++n) {
        auto *session  = server.registerSession(session_registry_test::walk_session::transport_io_type{}, session_registry_test::chosen(n));
        session->tag   = static_cast<int>(n);
        session->order = &order;
        came.push_back(static_cast<int>(n));
    }
    ASSERT_LE(slots, 64 * server.session_count() + 1024) << "the table is still sparse: the case proves nothing";
    ASSERT_TRUE(walk_door::kept(server)) << "the index was dropped: the case proves nothing";
    server.stream('y');
    ASSERT_EQ(order.size(), came.size() + 2u);
    EXPECT_EQ(std::vector<int>(order.begin() + 2, order.end()), came) << "a kept index was not read: the table's order";
}

// =============================================================================
// A registry copied or moved, a registry being destroyed, an erase by position
// =============================================================================

// A copy carries the sessions and the cap, and no index: the index's places name one another, and copied as they were
// they named the original's -- changed under the copy, then freed with it. A broadcast on the copy after the original
// changed and died reaches each of its sessions once; the copy lists them at its first broadcast that walks a sparse
// table. A copy assignment the same.
TEST(SessionRegistry, ACopyCarriesTheSessionsAndNoIndex) {
    using session_registry_test::walk_door;
    using session_registry_test::walk_server;
    using tio = session_registry_test::walk_session::transport_io_type;
    for (bool assign : {false, true}) {
        auto original = std::make_unique<walk_server>();
        session_registry_test::sparse(*original, 3);
        original->set_max_sessions(64);
        ASSERT_TRUE(walk_door::kept(*original)) << "the original keeps no index: the case proves nothing";
        std::optional<walk_server> copied;
        if (assign) {
            auto &target = copied.emplace();
            target.registerSession(tio{}); // what the assignment replaces
            target = *original;
        } else {
            copied.emplace(*original);
        }
        walk_server &copy = *copied;
        EXPECT_FALSE(walk_door::kept(copy)) << (assign ? "assigned" : "copied") << ": the index came along";
        EXPECT_TRUE(walk_door::order_whole(copy));
        EXPECT_EQ(copy.session_count(), 5u);
        EXPECT_EQ(copy.max_sessions(), 64u);
        original->registerSession(tio{});                              // the original changes
        original->unregisterSession(session_registry_test::chosen(1)); // (its session stays the copy's)
        original.reset();                                              // and dies
        copy.stream('x');
        EXPECT_EQ(session_registry_test::not_sent_once(copy), 0u) << (assign ? "assigned" : "copied");
        EXPECT_TRUE(walk_door::order_whole(copy)) << (assign ? "assigned" : "copied");
    }
}

// A move copies, as in 3.3.0, whose declared destructor left the registry no move operation: the source keeps its
// sessions -- whose server() names it, and whose end it must find -- and its index, its table unchanged; the
// destination gets the sessions and the cap and no index. Each serves its sessions once; the source still finds the end
// of one of them; and once the source is gone the destination's broadcast reaches each of its sessions once. A move
// assignment the same.
TEST(SessionRegistry, AMoveCopiesTheSourceKeepsItsSessionsAndItsIndexTheDestinationGetsNone) {
    using session_registry_test::walk_door;
    using session_registry_test::walk_server;
    using tio        = session_registry_test::walk_session::transport_io_type;
    const auto reset = [](walk_server &server) {
        for (auto const &[id, session] : server.sessions())
            session->received = 0;
    };
    for (bool assign : {false, true}) {
        char const *how    = assign ? "move-assigned" : "moved";
        auto        source = std::make_unique<walk_server>();
        session_registry_test::sparse(*source, 3);
        source->set_max_sessions(64);
        ASSERT_TRUE(walk_door::kept(*source)) << "the source keeps no index: the case proves nothing";
        std::optional<walk_server> moved_into;
        if (assign) {
            auto &target = moved_into.emplace();
            target.registerSession(tio{}); // what the assignment replaces
            target = std::move(*source);
        } else {
            moved_into.emplace(std::move(*source));
        }
        walk_server &moved = *moved_into;
        EXPECT_FALSE(walk_door::kept(moved)) << how << ": the index came along";
        EXPECT_TRUE(walk_door::order_whole(moved)) << how;
        EXPECT_EQ(moved.session_count(), 5u) << how;
        EXPECT_EQ(moved.max_sessions(), 64u) << how;
        EXPECT_EQ(source->session_count(), 5u) << how << ": the source gave its sessions away";
        EXPECT_TRUE(walk_door::kept(*source)) << how << ": the source dropped its index";
        EXPECT_TRUE(walk_door::order_whole(*source)) << how;
        reset(*source);
        source->stream('s');
        EXPECT_EQ(session_registry_test::not_sent_once(*source), 0u) << how << ": the source's broadcast";
        reset(moved);
        moved.stream('d');
        EXPECT_EQ(session_registry_test::not_sent_once(moved), 0u) << how << ": the destination's broadcast";
        source->unregisterSession(session_registry_test::chosen(1)); // its end, told to the server its session names
        EXPECT_EQ(source->session_count(), 4u) << how << ": the source did not find the end of its session";
        EXPECT_EQ(moved.session_count(), 5u) << how;
        source.reset();
        reset(moved);
        moved.stream('x');
        EXPECT_EQ(session_registry_test::not_sent_once(moved), 0u) << how << ": after the source died";
        EXPECT_TRUE(walk_door::order_whole(moved)) << how;
    }
}

// A registry assigned another's sessions lets its old ones go outside its table: the incoming table is built first,
// then put in place, and the old one dies as a local -- a destructor of an old session that registers a session on its
// server, or takes one out, acts on the table the registry holds, never on one being assigned. The table's own copy
// assignment cleared it first and took the other's entries in after: a successor a destructor registered under its own
// id went back into the slot being cleared, and the clear destroyed it.
TEST(SessionRegistry, ARegistryAssignedLetsItsOldSessionsGoOutsideItsTable) {
    using tio = session_registry_test::ending_session::transport_io_type;
    session_registry_test::ledger        book;
    session_registry_test::ending_server source;
    for (int i = 0; i < 3; ++i)
        ASSERT_NE(source.registerSession(tio{}, book), nullptr);
    session_registry_test::ending_server target;
    for (int i = 0; i < 8; ++i)
        ASSERT_NE(target.registerSession(tio{}, book), nullptr);
    book.destroyed = 0;
    book.armed     = at_end::register_successor; // the first old session destroyed registers its successor under its id
    target         = source;
    EXPECT_EQ(book.read, 1u) << "the successor was refused";
    EXPECT_EQ(book.destroyed, 8u) << "the assignment destroyed " << book.destroyed << " sessions of the 8 it replaced";
    EXPECT_EQ(target.session_count(), 3u + 1u) << "the assigned registry: the other's 3 sessions and the successor";
    target.stream('x');
    std::size_t reached = 0;
    for (auto const &[id, session] : target.sessions())
        reached += session->received;
    EXPECT_EQ(reached, 4u);
}

// The registry being destroyed registers no session: each of its sessions' destructors asks for one, and each is
// refused as past the cap -- its transport closed, nullptr. One registered there would outlive the one walk of the table
// that ends the registry, in a table that must not grow under that walk, and die after the broadcast's scratch vector
// and the index it reaches.
TEST(SessionRegistry, ARegistryBeingDestroyedRegistersNoSession) {
    for (bool sparse : {false, true}) {
        session_registry_test::ledger book;
        {
            session_registry_test::ending_server server;
            server.sessions().rehash(sparse ? 4096 : 1024); // the table does not grow below, at the parent either
            for (int i = 0; i < (sparse ? 4 : 16); ++i)
                server.registerSession(session_registry_test::ending_session::transport_io_type{}, book);
            server.stream('w');
            EXPECT_EQ(session_registry_test::ending_door::kept(server), sparse);
            book.register_at_end = true;
        }
        const std::size_t count = sparse ? 4 : 16;
        EXPECT_EQ(book.late_made, 0u) << "a registry being destroyed registered a session";
        EXPECT_EQ(book.late_refused, count);
        EXPECT_EQ(book.closed, count) << "a refused registration left its transport open";
        EXPECT_EQ(book.late_destroyed, 0u);
        EXPECT_EQ(book.destroyed, count);
    }
}

// An extraction erases by position: the registry unlists the session there too, before the table erases it.
TEST(SessionRegistry, AnExtractionUnlistsTheSession) {
    using session_registry_test::walk_door;
    session_registry_test::walk_server server;
    session_registry_test::sparse(server, 3);
    ASSERT_TRUE(walk_door::kept(server));
    auto taken = server.extractSession(session_registry_test::chosen(2));
    ASSERT_TRUE(taken.second);
    EXPECT_FALSE(walk_door::lists(server, session_registry_test::chosen(2))) << "the extraction left its session listed";
    EXPECT_TRUE(walk_door::order_whole(server));
    EXPECT_EQ(server.session_count(), 4u);
    server.stream('x');
    EXPECT_EQ(session_registry_test::not_sent_once(server), 0u);
}

// =============================================================================
// An allocation that fails in the index
// =============================================================================

// A broadcast that walks a sparse table lists its sessions; each allocation it makes fails in turn. The scratch
// vector's (the first) fails the broadcast before it sends anything; one of the index's drops the index and the
// broadcast sends to each session once all the same. The next broadcast sends to each once and lists them.
TEST(SessionRegistry, AnAllocationTheIndexCannotMakeDropsItAndEachSessionIsSentToOnce) {
    if (!qb::test::global_allocation::replaced)
        GTEST_SKIP() << "this sanitizer's runtime defines every global allocation form: none is replaced, none fails";
    using session_registry_test::walk_door;
    std::size_t dropped = 0;
    for (long fail_at = 0; fail_at < 8; ++fail_at) {
        session_registry_test::walk_server server; // three sessions in a table of 4 096 slots, no broadcast yet
        for (int i = 0; i < 3; ++i)
            server.registerSession(session_registry_test::walk_session::transport_io_type{});
        server.sessions().rehash(4096);
        ASSERT_FALSE(walk_door::kept(server));
        const std::size_t before        = session_registry_alloc::failed;
        bool              threw         = false;
        session_registry_alloc::fail_in = fail_at;
        try {
            server.stream('a');
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        session_registry_alloc::fail_in = -1;
        const bool  hit                 = session_registry_alloc::failed != before;
        std::size_t wrong               = 0;
        for (auto const &[id, session] : server.sessions())
            wrong += session->received != (threw ? 0u : 1u) ? 1 : 0;
        EXPECT_EQ(wrong, 0u) << "allocation " << fail_at << (threw ? ": the broadcast threw" : "");
        EXPECT_TRUE(walk_door::order_whole(server)) << "allocation " << fail_at;
        if (hit && !threw) {
            EXPECT_FALSE(walk_door::kept(server)) << "allocation " << fail_at << " failed in the index, which was kept";
            ++dropped;
        }
        server.stream('b');
        for (auto const &[id, session] : server.sessions())
            EXPECT_EQ(session->received, threw ? 1u : 2u) << "allocation " << fail_at << ": the next broadcast";
        EXPECT_TRUE(walk_door::kept(server)) << "allocation " << fail_at << ": the next broadcast listed nothing";
        EXPECT_TRUE(walk_door::order_whole(server));
    }
    std::cout << "[  COUNT   ] a listing broadcast: " << dropped << " of its allocations failed in the index\n";
    EXPECT_GE(dropped, 2u) << "no allocation of the index was failed: the case proves nothing";
}

// A registration while the index is kept; each of its allocations fails in turn: the session's (the registration
// throws, nothing registered), the table's entry (the same), its place in the index (registered, the index dropped).
// The next broadcast sends to each session the table holds once.
TEST(SessionRegistry, ARegistrationWhoseIndexPlaceCannotBeMadeIsRegisteredAndTheIndexDropped) {
    if (!qb::test::global_allocation::replaced)
        GTEST_SKIP() << "this sanitizer's runtime defines every global allocation form: none is replaced, none fails";
    using session_registry_test::walk_door;
    std::size_t registered_unlisted = 0;
    for (long fail_at = 0; fail_at < 6; ++fail_at) {
        session_registry_test::walk_server server;
        session_registry_test::sparse(server, 3);
        ASSERT_TRUE(walk_door::kept(server));
        const std::size_t                    before = session_registry_alloc::failed;
        session_registry_test::walk_session *made   = nullptr;
        bool                                 threw  = false;
        session_registry_alloc::fail_in             = fail_at;
        try {
            made = server.registerSession(session_registry_test::walk_session::transport_io_type{});
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        session_registry_alloc::fail_in = -1;
        const bool hit                  = session_registry_alloc::failed != before;
        EXPECT_EQ(server.session_count(), made ? 6u : 5u) << "allocation " << fail_at;
        EXPECT_TRUE(walk_door::order_whole(server)) << "allocation " << fail_at;
        if (hit && made) {
            EXPECT_FALSE(walk_door::kept(server)) << "allocation " << fail_at << " failed in the index, which was kept";
            ++registered_unlisted;
        }
        EXPECT_TRUE(made || threw) << "allocation " << fail_at;
        server.stream('b');
        EXPECT_EQ(session_registry_test::not_sent_once(server), 0u) << "allocation " << fail_at;
        EXPECT_TRUE(walk_door::order_whole(server));
    }
    std::cout << "[  COUNT   ] a registration: " << registered_unlisted << " registered with its place in the index refused\n";
    EXPECT_GE(registered_unlisted, 1u) << "no place in the index was refused: the case proves nothing";
}

// =============================================================================
// What a program that never broadcasts pays
// =============================================================================

// A registration and an erase allocate on a table a burst left sparse what they allocate on one that never grew; once
// a broadcast lists the sessions, a registration allocates one more at most (its place in the index), an erase nothing.
TEST(SessionRegistry, ARegistrationAndAnEraseAllocateWhatTheyDidUntilABroadcastListsTheSessions) {
    if (!qb::test::global_allocation::replaced)
        GTEST_SKIP() << "this sanitizer's runtime defines every global allocation form: none is replaced, none counted";
    using session_registry_test::walk_server;
    using session_registry_test::walk_session;
    constexpr std::size_t kCycles = 256;
    const auto            cost    = [](walk_server &server) {
        for (int i = 0; i < 8; ++i) // the generator's first draw, the tables' growth: outside the count
            server.unregisterSession(server.registerSession(walk_session::transport_io_type{})->id());
        std::array<std::size_t, 2> made{};
        for (std::size_t i = 0; i < kCycles; ++i) {
            session_registry_alloc::made     = 0;
            session_registry_alloc::counting = true;
            auto *session                    = server.registerSession(walk_session::transport_io_type{});
            session_registry_alloc::counting = false;
            made[0] += session_registry_alloc::made;
            const auto id                    = session->id();
            session_registry_alloc::made     = 0;
            session_registry_alloc::counting = true;
            server.unregisterSession(id);
            session_registry_alloc::counting = false;
            made[1] += session_registry_alloc::made;
        }
        return made;
    };
    walk_server never_grew;
    const auto  dense = cost(never_grew);

    walk_server           burst;
    std::vector<qb::uuid> gone;
    for (std::size_t i = 0; i < 4096; ++i)
        gone.push_back(burst.registerSession(walk_session::transport_io_type{})->id());
    gone.erase(gone.begin(), gone.begin() + 3);
    for (auto const &id : gone)
        burst.unregisterSession(id);
    const auto sparse = cost(burst);
    burst.stream('s'); // lists the sessions
    const auto listed = cost(burst);

    std::cout << "[  COUNT   ] allocations of " << kCycles << " registrations / erases: a table that never grew " << dense[0] << " / "
              << dense[1] << ", sparse " << sparse[0] << " / " << sparse[1] << ", sparse and listed " << listed[0] << " / " << listed[1]
              << "\n";
    EXPECT_EQ(sparse[0], dense[0]) << "a registration on a table a burst left sparse allocates more";
    EXPECT_EQ(sparse[1], dense[1]) << "an erase on a table a burst left sparse allocates more";
    EXPECT_LE(listed[0], dense[0] + kCycles) << "a registration with the sessions listed: one place in the index at most";
    EXPECT_EQ(listed[1], dense[1]) << "an erase with the sessions listed allocates";
}

// The registry's end lets its sessions go one at a time, to tell each one somebody else still owns (Huly QB-1284): they
// die in the order the table's own clear() destroys them, which is the order they died in when the table was destroyed
// in place.
namespace session_registry_test {
struct dying_server;
struct dying_session {
    using base_io_t = dying_session;
    struct transport_io_type {
        void
        close() noexcept {}
    };
    dying_session(dying_server &, std::vector<std::uint32_t> &order, std::uint32_t n)
        : _order(order)
        , _n(n) {}
    ~dying_session() {
        _order.push_back(_n);
    }
    transport_io_type &
    transport() noexcept {
        return _transport;
    }
    void
    start() noexcept {}
    [[nodiscard]] qb::uuid
    id() const noexcept {
        return chosen(_n);
    }
    void
    disconnect() noexcept {}

private:
    std::vector<std::uint32_t> &_order;
    std::uint32_t               _n;
    transport_io_type           _transport;
};
struct dying_server : public qb::io::async::io_handler<dying_server, dying_session> {};
} // namespace session_registry_test

TEST(SessionRegistry, TheSessionsOfARegistryThatEndsDieInTheOrderItsTableClearsThem) {
    using namespace session_registry_test;
    for (const std::uint32_t count : {1u, 2u, 3u, 16u, 300u}) {
        std::vector<std::uint32_t> at_the_end, at_a_clear;
        {
            dying_server ending;
            for (std::uint32_t n = 1; n <= count; ++n)
                ASSERT_NE(ending.registerSession(dying_session::transport_io_type{}, at_the_end, n), nullptr);
        }
        {
            dying_server cleared;
            for (std::uint32_t n = 1; n <= count; ++n)
                ASSERT_NE(cleared.registerSession(dying_session::transport_io_type{}, at_a_clear, n), nullptr);
            cleared.sessions().clear();
        }
        ASSERT_EQ(at_the_end.size(), count);
        EXPECT_EQ(at_the_end, at_a_clear) << count << " sessions";
    }
}

// A frame of a registry's lifetime is an automatic object of one call: never copied, moved or allocated, so that
// frames end in the reverse of the order they were made in.
static_assert(!std::is_copy_constructible_v<qb::io::async::detail::registry_lifetime::frame>);
static_assert(!std::is_move_constructible_v<qb::io::async::detail::registry_lifetime::frame>);
static_assert(!std::is_move_assignable_v<qb::io::async::detail::registry_lifetime::frame>);
template <typename Frame>
concept allocated_with_new = requires(qb::io::async::detail::registry_lifetime *owner) { new Frame(owner); };
static_assert(!allocated_with_new<qb::io::async::detail::registry_lifetime::frame>);
