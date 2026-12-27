/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/tcp/connector-alloc.cpp
 * @brief A connect met by a want of memory: each allocation of `connector::run()` fails in turn (Huly QB-1284), then each
 *        allocation of what the loop does of the connect after it (Huly QB-1392).
 *
 * A connect over several addresses with a deadline registers three things on the loop, one after the other: the watcher
 * of its descriptor, the deadline's timer, an attempt's. One that cannot be made is thrown out of `run()`, and what was
 * registered before it goes: a program that keeps the connector finds no timer of it on the loop, no completion called
 * then or later, and itself the connector's one owner. A client that cannot make its protocol is not made: its constructor
 * throws.
 *
 * Once `run()` has returned nobody is left to throw to: a connect whose next step, or whose failure put to the loop's next
 * turn, is refused its memory is told to its completion, once -- the failure it met, or the want of memory where that is
 * what ended it --, and leaves nothing on the loop. 3.3.0 destroyed the connector with the completion never called, a
 * deadline or not, and the coroutine that awaited it never resumed. Alone in its binary: it replaces the global
 * allocation functions.
 *
 * No case waits for a span of the connector's: the share of the deadline given to an address that never answers is out at
 * once here, where the connector asks for it, and what bounds a connect that is lost is a number of the loop's passes.
 */

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <functional>
#include <iostream>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

// The one declaration of `connect_attempt_budget()`, before it is replaced under its name below.
#include <qb/io/tcp/socket.h>
#ifdef QB_HAS_SSL
#include <qb/io/tcp/ssl/socket.h>
#endif

namespace connector_alloc_test {
/// The connect just begun on this thread is one that never answers.
inline constinit thread_local bool never_answers = false;
} // namespace connector_alloc_test

namespace qb::io::tcp {
/// The share of its deadline a connector of this file gives an address: the product's, and one that is out at once for an
/// address that never answers. How long the product's is has its own cases (`connect_attempt_budget()`).
[[nodiscard]] inline qb::duration
share_of_the_case(qb::duration const remaining, std::size_t const left) noexcept {
    return connector_alloc_test::never_answers ? qb::duration{std::chrono::milliseconds{1}} : connect_attempt_budget(remaining, left);
}
} // namespace qb::io::tcp

// The connector, a template instantiated in this file, asks for the share by the name it reads here.
#ifdef QB_IO_ASYNC_TCP_CONNECTOR_H
#error "qb/io/async/tcp/connector.h was included before the share of an address was replaced: its connector would wait for the real one"
#endif
#pragma push_macro("connect_attempt_budget")
#define connect_attempt_budget share_of_the_case
#include <qb/io/async/tcp/connector.h>
#pragma pop_macro("connect_attempt_budget")

#include <qb/io/async.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/listener.h>

#include "qb_test_global_allocation.h"

static_assert(qb::test::global_allocation::replaced, "this binary is registered where a program can replace the global allocation functions");

namespace connector_alloc_test {

/// The allocations this thread made while armed; the `fail_at`-th of them fails (from 0; -1: none), with every one after
/// it where the want `lasts`.
inline constinit thread_local bool armed = false, lasts = false;
inline constinit thread_local int  made = 0, fail_at = -1;

} // namespace connector_alloc_test

bool
qb::test::global_allocation::admit(std::size_t) noexcept {
    using namespace connector_alloc_test;
    if (!armed)
        return true;
    const int rank = made++;
    return fail_at < 0 || (lasts ? rank < fail_at : rank != fail_at);
}

namespace connector_alloc_test {

using qb::io::async::listener;

/// Whether a log line of the code under test is an allocation: `qb::io::cout`, the fallback of a build without a logger,
/// builds it in memory. Its statement keeps what it throws: a line refused its memory is lost, and nothing else is.
#if defined(QB_STDOUT_LOGGING) && !defined(QB_WITH_LOGGING)
inline constexpr bool a_line_is_an_allocation = true;
#else
inline constexpr bool a_line_is_an_allocation = false;
#endif

/// The loop's passes a wait makes before it gives up, each of a tenth of a millisecond at least: only a connect that is lost
/// makes them all, and a thread that the host stops makes none meanwhile.
inline constexpr int kMostPasses = 20000;

/// A connect that stays under way, on the descriptor of a listener the case owns: it allocates nothing of its own.
struct pending_socket {
    static inline thread_local qb::io::tcp::listener const *watched = nullptr;
    bool                                                    open    = false;

    [[nodiscard]] bool
    is_open() const noexcept {
        return open;
    }
    [[nodiscard]] auto
    native_handle() const noexcept {
        return watched->native_handle();
    }
    int
    n_connect(qb::io::uri const &) noexcept {
        return n_connect(qb::io::endpoint{});
    }
    int
    n_connect(qb::io::endpoint const &) noexcept {
        open = true;
        qb::io::socket::set_last_errno(EINPROGRESS);
        return -1;
    }
    [[nodiscard]] int
    handshake_status() const noexcept {
        return 0;
    }
    template <typename T>
    int
    get_optval(int, int, T &out) const noexcept {
        out = T{};
        return 0;
    }
    void
    disconnect() noexcept {
        open = false;
    }
};

struct count_it {
    int *completions;
    void
    operator()(pending_socket &&) const noexcept {
        ++*completions;
    }
};
using connector = qb::io::async::tcp::connector<pending_socket, count_it>;

/// What the program finds after a run() one of whose allocations failed, or none did.
struct outcome {
    bool        listening   = false;
    bool        threw       = false;
    int         allocations = 0;
    std::size_t added       = 99; ///< handlers the loop has that it had not before run()
    std::size_t added_later = 99; ///< the same after the loop ran
    int         completions = 99;
    long        owners      = 0;
};

outcome
run_with_a_failing_allocation(int const failing) {
    outcome     seen;
    std::thread worker([&seen, failing] { // a thread of its own: its pools are empty, each thing registered is an allocation
        qb::io::async::init();
        {
            qb::io::tcp::listener watched;
            seen.listening          = watched.listen_v4(0, "127.0.0.1") == 0;
            pending_socket::watched = &watched;
            int        completions  = 0;
            auto const op           = std::make_shared<connector>(
                count_it{&completions}, std::vector<qb::io::endpoint>(3, qb::io::endpoint().as_in("127.0.0.1", 9)), std::string{}, 60.);
            const std::size_t before = listener::current.size();
            made                     = 0;
            fail_at                  = failing;
            armed                    = true;
            try {
                op->run();
            } catch (std::bad_alloc const &) {
                seen.threw = true;
            }
            armed            = false;
            seen.allocations = made;
            seen.added       = listener::current.size() - before;
            seen.owners      = op.use_count();
            for (int pass = 0; pass < 8; ++pass)
                qb::io::async::run(EVRUN_NOWAIT);
            seen.added_later = listener::current.size() - before;
            seen.completions = completions;
            listener::current.clear(); // a connect still under way goes with its loop
        }
    });
    worker.join();
    return seen;
}

/// A client with a protocol of its own: the one thing its constructor asks memory for.
struct text_client : qb::io::use<text_client>::tcp::client<> {
    using Protocol = qb::protocol::text::command<text_client>;
    int messages   = 0;
    void
    on(Protocol::message &&) {
        ++messages;
    }
};

} // namespace connector_alloc_test

using namespace connector_alloc_test;

TEST(ConnectorAlloc, AStartThatFailsForWantOfMemoryLeavesNothingOfTheConnect) {
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL != 0
    GTEST_SKIP() << "MSVC's debug standard library allocates in functions it declares noexcept";
#endif
    const outcome whole = run_with_a_failing_allocation(-1);
    ASSERT_TRUE(whole.listening);
    ASSERT_FALSE(whole.threw);
    EXPECT_EQ(whole.added, 3u) << "the watcher, the deadline's timer and the attempt's";
    EXPECT_EQ(whole.owners, 2) << "a connect under way holds itself";
    std::cout << "[  COUNT   ] allocations of a run() over three addresses with a deadline: " << whole.allocations << "\n";
    int thrown = 0;
    for (int failing = 0; failing < whole.allocations; ++failing) {
        SCOPED_TRACE("allocation " + std::to_string(failing));
        const outcome seen = run_with_a_failing_allocation(failing);
        ASSERT_TRUE(seen.listening);
        ASSERT_GT(seen.allocations, failing) << "the allocation to refuse was not asked for";
        EXPECT_EQ(seen.completions, 0);
        if constexpr (a_line_is_an_allocation)
            if (!seen.threw) { // a line's: the connect is under way as if it had been written
                EXPECT_EQ(seen.added, whole.added);
                EXPECT_EQ(seen.added_later, whole.added_later);
                EXPECT_EQ(seen.owners, whole.owners);
                continue;
            }
        ++thrown;
        EXPECT_TRUE(seen.threw);
        EXPECT_EQ(seen.allocations, failing + 1) << "nothing is allocated after the one that failed";
        EXPECT_EQ(seen.added, 0u);
        EXPECT_EQ(seen.added_later, 0u);
        EXPECT_EQ(seen.owners, 1) << "the program's";
    }
    EXPECT_GE(thrown, 3) << "each of the three is an allocation: fewer, and a failure between two timers is not met";
}

TEST(ClientAlloc, AClientThatCannotMakeItsProtocolIsNotMade) {
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL != 0
    GTEST_SKIP() << "MSVC's debug standard library allocates in functions it declares noexcept";
#endif
    std::thread worker([] {
        qb::io::async::init();
        {
            const text_client first;
        } // what a thread makes once, for its first client
        const std::size_t before = listener::current.size();
        int               asked  = 0;
        for (int failing = -1; failing < asked; ++failing) {
            SCOPED_TRACE("allocation " + std::to_string(failing));
            bool threw = false, attached = false;
            made    = 0;
            fail_at = failing;
            armed   = true;
            try {
                text_client client;
                armed    = false;
                attached = client.protocol() != nullptr && client.protocol()->ok();
            } catch (std::bad_alloc const &) {
                threw = true;
            }
            armed = false;
            if (failing < 0) {
                asked = made;
                EXPECT_TRUE(attached);
            }
            EXPECT_EQ(threw, failing >= 0);
            EXPECT_EQ(listener::current.size(), before) << "what the loop had of it goes with it";
        }
        EXPECT_GE(asked, 2) << "the protocol, and its place on the client's list";
        text_client client; // the thread makes one as before
        EXPECT_TRUE(client.protocol()->ok());
    });
    worker.join();
}

// ---------------------------------------------------------------------------
// What the loop does of a connect after run() (Huly QB-1392)
// ---------------------------------------------------------------------------

namespace connector_alloc_test {

using namespace std::chrono_literals;
using qb::io::endpoint;

/// The answer to each connect of the thread, in order, one letter each:
///   'l'  refused late: the connect is under way, and its error is read by the loop -- ECONNREFUSED;
///   'L'  the same, the registration the connect before it gave back taken by a rival: this one's is a new one;
///   'n'  refused at once;
///   's'  silent: the connect is under way until its share of the deadline is out, which it is at once (`never_answers`);
///   't'  the step throws, as one of a program's own socket type may;
///   'c'  the connect reaches its listener.
inline constinit thread_local std::string_view plan;
inline constinit thread_local std::size_t      step = 0;
/// Starts another connect of the case's own kind, which stays under way: what the loop kept to register such a connect
/// with is its own. The case's `on_the_loop()` sets it.
inline thread_local std::function<void()> start_a_rival;
inline constinit thread_local bool        starting_a_rival = false;

void
let_a_rival_in() {
    const bool was_armed = std::exchange(armed, false);
    starting_a_rival     = true;
    start_a_rival();
    starting_a_rival = false;
    armed            = was_armed;
}

/// A qb socket whose connects are answered by `plan`: its descriptor, its connect and its TLS part are the real ones.
template <typename Base>
class planned : public Base {
public:
    planned() noexcept // not an aggregate: the connector's `Socket_{}` is a default construction
        : _rival(starting_a_rival) {}

    int
    n_connect(qb::io::uri const &remote) { // named by the connector, called by none of these cases: they give the addresses
        return Base::n_connect(remote);
    }
    template <typename... Host>
    requires requires(Base &base, endpoint const &ep, Host const &...host) { base.n_connect(ep, host...); }
    int
    n_connect(endpoint const &ep, Host const &...host) {
        if (_rival)
            return Base::n_connect(ep, host...);
        const char answer = step < plan.size() ? plan[step] : 'l';
        ++step;
        _asked  = true;
        _late   = answer == 'l' || answer == 'L';
        _silent = never_answers = (answer == 's');
        if (answer == 't')
            throw std::runtime_error("a connect step that throws");
        if (answer == 'n') {
            qb::io::socket::set_last_errno(ECONNREFUSED);
            return -1;
        }
        return Base::n_connect(ep, host...);
    }

    [[nodiscard]] auto
    native_handle() const noexcept { // a listener's never polls writable
        return _rival || _silent ? pending_socket::watched->native_handle() : Base::native_handle();
    }

    void
    disconnect() noexcept { // what the connector does between two attempts, the registration of the first given back
        if (!_rival && step < plan.size() && plan[step] == 'L')
            let_a_rival_in();
        Base::disconnect();
    }

    template <typename T>
    int
    get_optval(int level, int name, T &out) const {
        if (level == SOL_SOCKET && name == SO_ERROR && refused_late()) {
            out = T(ECONNREFUSED);
            return 0;
        }
        return Base::template get_optval<T>(level, name, out);
    }

private:
    bool _rival, _asked = false, _late = false, _silent = false;

    /// A STARTTLS connect's TCP step is the base's, never this class's: its answer is taken here, as the loop reads it.
    bool
    refused_late() const {
        if (_asked)
            return _late;
        const char answer = step < plan.size() ? plan[step] : 'c';
        ++step;
        return answer == 'l' || answer == 'L';
    }
};

using planned_tcp = planned<qb::io::tcp::socket>;
#ifdef QB_HAS_SSL
using planned_tls = planned<qb::io::tcp::ssl::socket>;
#endif

/// What the completion was told, and how often.
struct told {
    int             completions = 0;
    bool            open        = false;
    int             slot        = 0; ///< the thread's last error in the completion
    std::error_code typed;           ///< the code a completion of two arguments, or an awaiter, is given
};

/// What a program finds of a connect one of whose allocations on the loop failed, or none did.
struct loop_outcome {
    bool        under_way   = false; ///< run() left it so
    bool        escaped     = false; ///< an exception came out of the loop
    int         allocations = 0;     ///< the loop's, to the completion
    std::size_t left        = 99;    ///< handlers the loop has, once it is over, that it had not before
    bool        kept        = true;  ///< the connector outlived its end
    told        answer;
};

/// A completion of two arguments.
template <typename Socket>
struct tell_the_error {
    told *at;
    void
    operator()(Socket &&socket, std::error_code const &error) const {
        at->slot  = qb::io::socket::get_last_errno();
        at->open  = socket.is_open();
        at->typed = error;
        ++at->completions;
    }
};
/// A completion of one: the error is the thread's.
template <typename Socket>
struct tell_the_socket {
    told *at;
    void
    operator()(Socket &&socket) const {
        at->slot  = qb::io::socket::get_last_errno();
        at->open  = socket.is_open();
        at->typed = socket.is_open() ? std::error_code{} : std::error_code(at->slot, std::system_category());
#ifdef QB_HAS_SSL
        if constexpr (std::is_base_of_v<qb::io::tcp::ssl::socket, Socket>)
            if (socket.tls_failure())
                at->typed = socket.tls_failure();
#endif
        ++at->completions;
    }
};

/// What an awaiter answers: its word is `error()` alone.
void
answer_of(told &at, bool const open, std::error_code const &error) {
    at.open  = open;
    at.typed = error;
    at.slot  = error.value();
    ++at.completions;
}

/// The connect a case starts, by its addresses: what outlives its end if the connector does, and what holds the coroutine.
struct started {
    std::weak_ptr<void>                      connector;
    std::optional<qb::io::async::task<void>> coroutine;
};

/// A callback connect, by the connector itself: the program that calls `connect()` keeps nothing of it.
template <typename Socket, typename Completion, typename Negotiator = qb::io::async::tcp::no_negotiation>
started
by_callback(Completion completion, std::vector<endpoint> const &addresses, std::string host, double deadline = 0.) {
    auto const op = std::make_shared<qb::io::async::tcp::connector<Socket, Completion, Negotiator>>(std::move(completion), addresses,
                                                                                                    std::move(host), deadline);
    op->run();
    return {op, std::nullopt};
}

/// An awaited connect, its coroutine driven by hand to its suspension.
template <typename Socket>
started
by_coroutine(told *at, std::vector<endpoint> const &addresses, std::string host, qb::duration deadline = qb::duration::zero()) {
    started seen;
    seen.coroutine.emplace([](told *at, std::vector<endpoint> addresses, std::string host, qb::duration deadline) -> qb::io::async::task<void> {
        qb::io::async::tcp::connect_awaiter<Socket> op(std::move(addresses), std::move(host), deadline);
        auto const                                  socket = co_await op;
        answer_of(*at, socket.has_value(), op.error());
    }(at, addresses, std::move(host), deadline));
    seen.coroutine->handle().resume();
    return seen;
}

/**
 * @brief Starts a connect with memory to spare, then runs the loop to its completion with one allocation refused, or every
 *        one from it on where the want `lasting`.
 * @param start `(told &, std::vector<endpoint> const &) -> started`.
 */
template <typename Start>
loop_outcome
on_the_loop(std::string_view const answers, int const failing, bool const lasting, Start const start) {
    loop_outcome seen;
    std::thread  worker([&] { // a thread of its own: its pools are empty, its loop holds nothing
        qb::io::async::init();
        (void) qb::io::async::coro_scheduler();
        {
            qb::io::tcp::listener answering; // its backlog completes a TCP connect: a descriptor that polls writable
            if (answering.listen_v4(0, "127.0.0.1") != 0)
                return;
            pending_socket::watched     = &answering;
            plan                        = answers;
            step                        = 0;
            const std::size_t    before = listener::current.size();
            const endpoint       server = endpoint().as_in("127.0.0.1", answering.local_endpoint().port());
            told                 untold;
            std::vector<started> rivals;
            std::size_t          theirs = 0; // their handlers
            start_a_rival               = [&] {
                const std::size_t held = listener::current.size();
                rivals.push_back(start(untold, std::vector<endpoint>{server}));
                theirs += listener::current.size() - held;
            };
            started connect = start(seen.answer, std::vector<endpoint>(answers.size(), server));
            seen.under_way  = seen.answer.completions == 0 && listener::current.size() > before;
            made            = 0;
            fail_at         = failing;
            lasts           = lasting;
            armed           = true;
            for (int pass = 0, idle = 0; seen.answer.completions == 0 && idle < 8 && pass < kMostPasses; ++pass) {
                try {
                    qb::io::async::run(EVRUN_NOWAIT);
                } catch (...) {
                    seen.escaped = true;
                }
                idle = listener::current.size() > before + theirs ? 0 : idle + 1; // a connect that is lost leaves nothing to wait for
                std::this_thread::sleep_for(100us);
            }
            armed            = false;
            seen.allocations = made;
            for (int pass = 0, idle = 0; idle < 8 && pass < kMostPasses; ++pass) { // a second completion, if one is to come
                qb::io::async::run(EVRUN_NOWAIT);
                if (listener::current.size() > before + theirs) { // the program's next connect: its answer takes the time it takes
                    idle = 0;
                    std::this_thread::sleep_for(100us);
                } else
                    ++idle;
            }
            seen.left = listener::current.size() - before - theirs;
            seen.kept = !connect.connector.expired();
            connect.coroutine.reset();
            rivals.clear();
            start_a_rival = nullptr;
            listener::current.clear();
        }
    });
    worker.join();
    return seen;
}

/// Each allocation of the loop's refused in turn, alone and then with every one after it: a connect whose every address is
/// refused is told once, by the refusal it met or by the want of memory that ended it, and nothing of it is left.
template <typename Start>
void
each_refused_allocation_is_told_once(char const *what, std::string_view const answers, Start const start) {
    SCOPED_TRACE(std::string(what) + ", the addresses " + std::string(answers));
    const loop_outcome whole = on_the_loop(answers, -1, false, start);
    ASSERT_TRUE(whole.under_way) << "the connect ended in run(): the loop has nothing to tell";
    ASSERT_EQ(whole.answer.completions, 1);
    ASSERT_EQ(whole.answer.typed, std::error_code(ECONNREFUSED, std::system_category())) << whole.answer.typed.message();
    int own = 0, memory = 0;
    for (const bool lasting : {false, true}) {
        for (int failing = 0; failing < whole.allocations; ++failing) {
            SCOPED_TRACE("allocation " + std::to_string(failing) + (lasting ? " and every one after it" : ""));
            const loop_outcome seen = on_the_loop(answers, failing, lasting, start);
            ASSERT_TRUE(seen.under_way);
            ASSERT_GT(seen.allocations, failing) << "the allocation to refuse was not asked for";
            EXPECT_EQ(seen.answer.completions, 1) << "the program is told once that its connect failed";
            EXPECT_FALSE(seen.answer.open);
            EXPECT_FALSE(seen.escaped);
            EXPECT_EQ(seen.left, 0u);
            EXPECT_FALSE(seen.kept) << "the connector outlived its completion";
            if (seen.answer.completions == 0)
                continue;
            EXPECT_EQ(seen.answer.typed.category(), std::system_category());
            EXPECT_EQ(seen.answer.typed.value(), seen.answer.slot);
            if (seen.answer.typed.value() == ECONNREFUSED)
                ++own;
            else if (seen.answer.typed.value() == qb::io::socket_error_no_memory)
                ++memory;
            else
                ADD_FAILURE() << "told neither the refusal it met nor the want of memory: " << seen.answer.typed.message();
        }
    }
    std::cout << "[  COUNT   ] " << what << ", " << answers << ": " << whole.allocations << " allocations on the loop; refused, " << own
              << " told the connect's own refusal, " << memory << " the want of memory\n";
    EXPECT_GE(whole.allocations, 1) << "the failure is put to the loop's next turn: at least one allocation";
    EXPECT_GE(own, 1);
    if (answers.find('L') != std::string_view::npos) {
        EXPECT_GE(memory, 1) << "an address after the first is watched by a new registration: an allocation, refused in its turn";
    }
}

/// The three forms, over a plain socket or a TLS one.
template <typename Socket>
void
each_form_is_told_once(std::string const &kind, std::string_view const answers, int const deadline) {
    each_refused_allocation_is_told_once((kind + ", a callback of the socket and the error").c_str(), answers,
                                         [deadline](told &at, std::vector<endpoint> const &addresses) {
                                             return by_callback<Socket>(tell_the_error<Socket>{&at}, addresses, "localhost", deadline);
                                         });
    each_refused_allocation_is_told_once((kind + ", a callback of the socket").c_str(), answers,
                                         [deadline](told &at, std::vector<endpoint> const &addresses) {
                                             return by_callback<Socket>(tell_the_socket<Socket>{&at}, addresses, "localhost", deadline);
                                         });
    each_refused_allocation_is_told_once((kind + ", a coroutine").c_str(), answers,
                                         [deadline](told &at, std::vector<endpoint> const &addresses) {
                                             return by_coroutine<Socket>(&at, addresses, "localhost", std::chrono::seconds(deadline));
                                         });
}

/// Every way the loop goes on to a connect's next step: the refusal of the last address, or of one before others, each
/// with a deadline and with none; and an address whose share of the deadline is out.
template <typename Socket>
void
each_way_of_the_loop_is_told_once(std::string const &kind) {
    for (int const deadline : {60, 0})
        for (std::string_view const answers : {"l", "ln", "lL", "lLn", "lLL"})
            each_form_is_told_once<Socket>(kind + (deadline ? ", a deadline" : ", no deadline"), answers, deadline);
    each_form_is_told_once<Socket>(kind + ", a share of the deadline", "sL", 60);
}

} // namespace connector_alloc_test

TEST(ConnectorAlloc, AFailureTheLoopMeetsIsToldWhicheverAllocationIsRefused) {
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL != 0
    GTEST_SKIP() << "MSVC's debug standard library allocates in functions it declares noexcept";
#endif
    each_way_of_the_loop_is_told_once<planned_tcp>("TCP");
}

#ifdef QB_HAS_SSL
TEST(ConnectorAlloc, ATlsConnectsFailureTheLoopMeetsIsToldWhicheverAllocationIsRefused) {
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL != 0
    GTEST_SKIP() << "MSVC's debug standard library allocates in functions it declares noexcept";
#endif
    each_way_of_the_loop_is_told_once<planned_tls>("TLS");
}

namespace connector_alloc_test {

/// The upgrade is agreed before a byte is exchanged: the TLS handshake starts on the turn the TCP connect completes.
struct upgrade_at_once {
    static constexpr bool                    enabled = true;
    static inline constinit thread_local int asked   = 0;

    qb::io::async::tcp::starttls_action
    advance(qb::io::tcp::socket &, int) noexcept {
        ++asked;
        return qb::io::async::tcp::starttls_action::upgrade;
    }
};

} // namespace connector_alloc_test

TEST(ConnectorAlloc, AStarttlsConnectsFailureTheLoopMeetsIsToldWhicheverAllocationIsRefused) {
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL != 0
    GTEST_SKIP() << "MSVC's debug standard library allocates in functions it declares noexcept";
#endif
    using qb::io::async::tcp::starttls_connect_awaiter;
    for (std::string_view const answers : {"l", "lL"})
        each_refused_allocation_is_told_once(
            "STARTTLS, a callback of the socket and the error", answers, [](told &at, std::vector<endpoint> const &addresses) {
                return by_callback<planned_tls, tell_the_error<planned_tls>, upgrade_at_once>({&at}, addresses, "localhost", 60.);
            });
    each_refused_allocation_is_told_once("STARTTLS, a coroutine", "l", [](told &at, std::vector<endpoint> const &addresses) {
        started seen;
        seen.coroutine.emplace([](told *at, qb::io::uri remote) -> qb::io::async::task<void> {
            starttls_connect_awaiter<planned_tls, upgrade_at_once> op(std::move(remote), 60s);
            auto const                                             socket = co_await op;
            answer_of(*at, socket.has_value(), op.error());
        }(&at, qb::io::uri{"tcp://127.0.0.1:" + std::to_string(addresses.front().port())}));
        seen.coroutine->handle().resume();
        return seen;
    });
}

namespace connector_alloc_test {

/// A name longer than what a string holds in itself: a copy of it is an allocation.
inline constexpr char kLongName[] = "a-name-no-short-string-holds.example.org";

/// What a STARTTLS connect does from the loop's first pass on, its `failing`-th allocation refused: the TCP connect completes,
/// the upgrade is agreed, and the server never answers the handshake.
struct upgrade_outcome {
    int  asked       = 0; ///< how often the negotiator was asked
    int  allocations = 0;
    told answer;
};

upgrade_outcome
upgrade_with_a_failing_allocation(int const failing) {
    upgrade_outcome seen;
    std::thread     worker([&seen, failing] { // a thread of its own: its pools are empty, the same allocations each time
        qb::io::async::init();
        {
            qb::io::tcp::listener silent;
            ASSERT_EQ(silent.listen_v4(0, "127.0.0.1"), 0);
            upgrade_at_once::asked = 0;
            plan                   = "c";
            step                   = 0;
            (void) by_callback<planned_tls, tell_the_error<planned_tls>, upgrade_at_once>(
                {&seen.answer}, {endpoint().as_in("127.0.0.1", silent.local_endpoint().port())}, kLongName, 60.);
            made    = 0;
            fail_at = failing;
            lasts   = false;
            armed   = true;
            for (int pass = 0; pass < kMostPasses && upgrade_at_once::asked == 0; ++pass) {
                qb::io::async::run(EVRUN_NOWAIT);
                std::this_thread::sleep_for(100us);
            }
            for (int pass = 0; pass < 16; ++pass) // asked again at each, if the connect was left where it was
                qb::io::async::run(EVRUN_NOWAIT);
            armed            = false;
            seen.allocations = made;
            seen.asked       = upgrade_at_once::asked;
            listener::current.clear();
        }
    });
    worker.join();
    return seen;
}

} // namespace connector_alloc_test

// The upgrade of a STARTTLS connect is agreed once, and what its TLS set-up is refused is told: 3.3.0 copied the host's name
// before the set-up, and a copy refused left the connect where it was, its negotiator asked again at each pass.
TEST(ConnectorAlloc, AStarttlsUpgradeIsAgreedOnceWhicheverAllocationIsRefused) {
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL != 0
    GTEST_SKIP() << "MSVC's debug standard library allocates in functions it declares noexcept";
#endif
    const upgrade_outcome whole = upgrade_with_a_failing_allocation(-1);
    ASSERT_EQ(whole.asked, 1);
    ASSERT_EQ(whole.answer.completions, 0) << "the server never answers: a connect ends here by its set-up alone";
    std::cout << "[  COUNT   ] allocations of a STARTTLS upgrade: " << whole.allocations << "\n";
    for (int failing = 0; failing < whole.allocations; ++failing) {
        SCOPED_TRACE("allocation " + std::to_string(failing));
        const upgrade_outcome seen = upgrade_with_a_failing_allocation(failing);
        ASSERT_GT(seen.allocations, failing) << "the allocation to refuse was not asked for";
        EXPECT_EQ(seen.asked, 1);
        if constexpr (a_line_is_an_allocation)
            if (seen.answer.completions == 0) // a line's: the handshake is under way
                continue;
        EXPECT_EQ(seen.answer.completions, 1);
        EXPECT_FALSE(seen.answer.open);
        EXPECT_TRUE(seen.answer.typed) << "its record says why";
    }
}

/**
 * @test The name a STARTTLS connect gives out is the caller's: it is whole after the connector is gone.
 * @brief `starttls_host()` answers by value, as in 3.3.0 (Huly QB-1392). The connector reads its own for the upgrade.
 */
TEST(ConnectorAlloc, TheNameAStarttlsConnectGivesOutOutlivesItsConnector) {
    told untold;
    auto op = std::make_shared<qb::io::async::tcp::connector<planned_tls, tell_the_error<planned_tls>, upgrade_at_once>>(
        tell_the_error<planned_tls>{&untold}, std::vector<endpoint>{}, std::string(kLongName), 60.);
    auto const               &name  = op->starttls_host();
    std::weak_ptr<void> const alive = op;
    op.reset();
    ASSERT_TRUE(alive.expired());
    [[maybe_unused]] const std::vector<std::string> since(16, std::string(sizeof kLongName - 1, 'x')); // where it was
    EXPECT_EQ(name, kLongName);
}
#endif

// ---------------------------------------------------------------------------
// The completion called in place keeps what a completion may do
// ---------------------------------------------------------------------------

namespace connector_alloc_test {

/// What a completion does besides counting itself.
enum class then { lets_its_connector_go, connects_again, throws };

/// A client that keeps its connector, as a program may, and lets it go when it is told: the connector's completion runs on.
struct client {
    std::shared_ptr<void> connector;
    std::string           name = "read by the completion after it let its connector go";
};

template <typename Socket>
struct do_it {
    told                    *at, *again;
    then                     what;
    std::unique_ptr<client> *owner;
    std::uint16_t            port;
    std::string              kept = "the completion's own, which goes with the connector";

    void
    operator()(Socket &&socket, std::error_code const &error) {
        armed = false; // memory is back: what follows is the program's
        tell_the_error<Socket>{at}(std::move(socket), error);
        switch (what) {
            case then::lets_its_connector_go:
                owner->reset();
                EXPECT_EQ(kept, "the completion's own, which goes with the connector");
                break;
            case then::connects_again:
                plan = "c";
                step = 0;
                qb::io::async::tcp::connect<qb::io::tcp::socket>(std::vector<endpoint>{endpoint().as_in("127.0.0.1", port)}, "",
                                                                 tell_the_error<qb::io::tcp::socket>{again}, 60s);
                break;
            case then::throws:
                throw std::runtime_error("a completion that throws");
        }
    }
};

/// Each completion, told in place of the loop's next turn for want of memory -- and with memory to spare, on that turn.
template <typename Socket>
void
a_completion_told_in_place_does_what_it_may() {
    for (then const what : {then::lets_its_connector_go, then::connects_again, then::throws}) {
        for (std::string_view const answers : {"l", "lL"}) {
            for (int failing = -1; failing < 2; ++failing) {
                SCOPED_TRACE("completion " + std::to_string(static_cast<int>(what)) + ", the addresses " + std::string(answers)
                             + ", allocation " + std::to_string(failing) + " and every one after it");
                std::unique_ptr<client> owner;
                told                    again;
                const loop_outcome      seen = on_the_loop(answers, failing, true, [&](told &at, std::vector<endpoint> const &addresses) {
                    using connector_type = qb::io::async::tcp::connector<Socket, do_it<Socket>>;
                    if (starting_a_rival)
                        return by_callback<Socket>(do_it<Socket>{&at, nullptr, what, nullptr, 0}, addresses, "localhost");
                    owner         = std::make_unique<client>();
                    auto const op = std::make_shared<connector_type>(do_it<Socket>{&at, &again, what, &owner, addresses.front().port()},
                                                                     addresses, std::string("localhost"), 60.);
                    if (what == then::lets_its_connector_go)
                        owner->connector = op;
                    op->run();
                    return started{op, std::nullopt};
                });
                ASSERT_TRUE(seen.under_way);
                EXPECT_EQ(seen.answer.completions, 1);
                EXPECT_FALSE(seen.answer.open);
                EXPECT_FALSE(seen.escaped) << "a completion's exception came out of the loop";
                EXPECT_EQ(seen.left, 0u);
                EXPECT_FALSE(seen.kept);
                EXPECT_EQ(again.completions, what == then::connects_again ? 1 : 0);
                EXPECT_EQ(again.open, what == then::connects_again) << again.typed.message();
            }
        }
    }
}

} // namespace connector_alloc_test

TEST(ConnectorAlloc, ACompletionToldInPlaceMayLetItsConnectorGoConnectAgainOrThrow) {
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL != 0
    GTEST_SKIP() << "MSVC's debug standard library allocates in functions it declares noexcept";
#endif
    a_completion_told_in_place_does_what_it_may<planned_tcp>();
#ifdef QB_HAS_SSL
    a_completion_told_in_place_does_what_it_may<planned_tls>();
#endif
}

// A step of a program's own socket type may throw what it likes: from run() to the program, from the loop to its
// completion, as a connect the connector ended with no error of a call.
TEST(ConnectorAlloc, AStepThatThrowsOnTheLoopFailsItsConnectOnce) {
    for (std::string_view const answers : {"lt", "ltl"}) {
        SCOPED_TRACE(std::string(answers));
        const loop_outcome seen = on_the_loop(answers, -1, false, [](told &at, std::vector<endpoint> const &addresses) {
            return by_callback<planned_tcp>(tell_the_error<planned_tcp>{&at}, addresses, "", 60.);
        });
        ASSERT_TRUE(seen.under_way);
        EXPECT_EQ(seen.answer.completions, 1);
        EXPECT_FALSE(seen.answer.open);
        EXPECT_EQ(seen.answer.typed, std::error_code(ECONNABORTED, std::system_category())) << seen.answer.typed.message();
        EXPECT_FALSE(seen.escaped);
        EXPECT_EQ(seen.left, 0u);
        EXPECT_FALSE(seen.kept);
    }
}
