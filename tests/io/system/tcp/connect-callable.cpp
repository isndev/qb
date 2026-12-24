/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/tcp/connect-callable.cpp
 * @brief A callback connect owns the completion it is given, or does not compile (Huly QB-1284).
 *
 * The six callback connects of qb/io/async/tcp/connector.h -- `connect<Socket>()` in four forms,
 * `starttls_connect<Socket, Negotiator>()` in two -- call their completion after they returned. Until 3.4 they kept a
 * callable given by its name as a reference: `auto cb = ...; connect<Socket>(uri, cb);`, the scope of `cb` ends, and
 * the completion called a dead object. They own it now, by the rule of qb/utility/owned_callable.h; which callables a door
 * may own, and why it refuses the others, is pinned by qb-io-test-unit-owned-callable, and that a connect refuses with
 * the rule's message by the build contracts qb-io-test-unit-owned-callable-*. Here, what the connector does with the one
 * it owns, at each door:
 *  - the name's scope may end before the answer (the case a sanitizer build reads as a use of a dead object where the
 *    connector kept a reference): one copy, no move, the caller's object not called;
 *  - a temporary and a moved object are moved in once, copied never;
 *  - the call operator that answers is the one 3.3.0 called: a const name's is the const one;
 *  - `std::ref(name)` shares the caller's object, whatever its class.
 *
 * Every case is hermetic: a loopback listener whose backlog completes the TCP handshake, nothing accepted.
 */

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/async/tcp/connector.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>
#include <qb/io/uri.h>
#ifdef QB_HAS_SSL
#include <qb/io/tcp/ssl/socket.h>
#endif

#include "../../shared/coroutine_test_support.h"

using namespace std::chrono_literals;

// A named namespace: these types are handed to a framework template (qb/scripts/check-coro-fixture-linkage.py).
namespace connect_callable_test {

using plain = qb::io::tcp::socket;
using error = std::error_code const &;
#ifdef QB_HAS_SSL
using secure = qb::io::tcp::ssl::socket;
#endif

/// The socket the completion of door `Door` takes: a plain one for the four connects, a secure one for the two
/// STARTTLS connects.
#ifdef QB_HAS_SSL
template <int Door>
using socket_of = std::conditional_t<(Door <= 4), plain, secure>;
#else
template <int Door>
using socket_of = plain;
#endif

/// What the probes count, reset by each case.
struct Counts {
    int                  copies  = 0;
    int                  moves   = 0;
    int                  answers = 0;
    int                  read    = 0;       ///< what the callable that answered last held
    int                  through = 0;       ///< 1: a non-const call operator answered; 2: a const one
    const volatile void *on      = nullptr; ///< the object that answered last
};
Counts counts;

// ---------------------------------------------------------------------------
// The callables of the run table, at each door
// ---------------------------------------------------------------------------

/// Copies and moves counted, and which object answers: a call does not change it.
template <typename Socket>
struct Probe {
    int value = 41;
    Probe()   = default;
    Probe(Probe const &from) noexcept
        : value(from.value) {
        ++counts.copies;
    }
    Probe(Probe &&from) noexcept
        : value(from.value) {
        ++counts.moves;
    }
    void
    operator()(Socket &&) const {
        counts.on   = this;
        counts.read = value;
        ++counts.answers;
    }
};

/// The same, changed by each call: no door owns one given by its name.
template <typename Socket>
struct Changing {
    int own    = 0; ///< answers of this very object
    Changing() = default;
    Changing(Changing const &) noexcept {
        ++counts.copies;
    }
    Changing(Changing &&) noexcept {
        ++counts.moves;
    }
    void
    operator()(Socket &&) {
        ++own;
        counts.on = this;
        ++counts.answers;
    }
};

/// Both call operators: `counts.through` says which one answered.
template <typename Socket>
struct Both {
    Both() = default;
    Both(Both const &) noexcept {
        ++counts.copies;
    }
    Both(Both &&) noexcept {
        ++counts.moves;
    }
    void
    operator()(Socket &&) {
        counts.through = 1;
        ++counts.answers;
    }
    void
    operator()(Socket &&) const {
        counts.through = 2;
        ++counts.answers;
    }
};

/// A type that does not copy, with the completion's second shape.
template <typename Socket>
struct MoveOnly {
    std::unique_ptr<int> held = std::make_unique<int>(7);
    void
    operator()(Socket &&, error) const {
        counts.on   = this;
        counts.read = *held;
        ++counts.answers;
    }
};

/// A polymorphic class that is not final: a copy made through this name would be a `Base`, and answer as one.
template <typename Socket>
struct Base {
    Base() = default;
    Base(Base const &) noexcept {
        ++counts.copies;
    }
    virtual ~Base() = default;
    virtual void
    operator()(Socket &&) const {
        counts.read = 1;
        ++counts.answers;
    }
};
template <typename Socket>
struct Derived : Base<Socket> {
    void
    operator()(Socket &&) const override {
        counts.read = 2;
        ++counts.answers;
    }
};
/// A polymorphic class that is final: no copy of it can be a slice.
template <typename Socket>
struct Sealed final : Base<Socket> {
    void
    operator()(Socket &&) const override {
        counts.on   = this;
        counts.read = 3;
        ++counts.answers;
    }
};

/// The error taken as const, the socket alone as non-const: the door calls with the error, and asks about that call.
template <typename Socket>
struct ErrorAsConst {
    void
    operator()(Socket &&, error) const {
        counts.through = 2;
        ++counts.answers;
    }
    void
    operator()(Socket &&) {
        counts.through = 1;
        ++counts.answers;
    }
};

void
on_plain(plain &&) {
    ++counts.answers;
}
#ifdef QB_HAS_SSL
void
on_secure(secure &&) {
    ++counts.answers;
}

/// A negotiation that fails at its first step: the STARTTLS connect completes with a socket never open.
struct declining {
    static constexpr bool enabled = true;
    qb::io::async::tcp::starttls_action
    advance(qb::io::tcp::socket &, int) {
        return qb::io::async::tcp::starttls_action::fail;
    }
};
#endif

// ---------------------------------------------------------------------------
// Callables given to one door
// ---------------------------------------------------------------------------

inline auto closure = [](plain &&) {
    ++counts.answers;
};
inline auto changing_closure = [calls = 0](plain &&) mutable {
    counts.read = ++calls;
    ++counts.answers;
};
template <typename... Fs>
struct Overloaded : Fs... {
    using Fs::operator()...;
};
template <typename... Fs>
Overloaded(Fs...) -> Overloaded<Fs...>;
inline auto overloaded = Overloaded{[](plain &&) { ++counts.answers; }, [](int) {}};

/// A member a `std::bind` expression names.
struct Receiver {
    int received = 0;
    void
    done(plain &&) {
        ++received;
        ++counts.answers;
    }
};
using Erased = std::function<void(plain &&)>;

/// A CRTP base that answers for the class derived from it.
template <typename D>
struct Step {
    void
    operator()(plain &&) const {
        static_cast<D const &>(*this).done();
        ++counts.answers;
    }
};
struct Load : Step<Load> {
    int more[4]{1, 2, 3, 41};
    void
    done() const {
        counts.read = more[3];
    }
};
/// A class that shares itself.
struct Shared : std::enable_shared_from_this<Shared> {
    void
    operator()(plain &&) const {
        counts.read = weak_from_this().expired() ? 1 : 2;
        ++counts.answers;
    }
};

/// A program that asks whether it may connect with a callable is answered as in 3.3.0: the refusal is the message, at
/// the call -- never a door that is not there, never an error in the question.
template <typename F>
concept connects = requires(qb::io::uri const &to, F &&f) { qb::io::async::tcp::connect<plain>(to, std::forward<F>(f)); };
static_assert(connects<decltype(closure) &> && connects<decltype(changing_closure) &> && connects<Base<plain> &> && connects<Shared &>);

class ConnectCallable : public ::testing::Test {
public:
    qb::io::tcp::listener server;
    std::uint16_t         port = 0;
    qb::io::uri           target;

    void
    SetUp() override {
        qb::io::test::reset_async_context();
        counts = {};
        ASSERT_EQ(server.listen_v4(0, "127.0.0.1"), 0);
        port = server.local_endpoint().port();
        ASSERT_NE(port, 0);
        target = qb::io::uri{"tcp://127.0.0.1:" + std::to_string(port)};
    }
    void
    TearDown() override {
        qb::io::async::listener::current.clear();
    }

    [[nodiscard]] std::vector<qb::io::endpoint>
    endpoints() const {
        return {qb::io::endpoint().as_in("127.0.0.1", port)};
    }

    /// One of the six callback connects, given `f` as the program gave it.
    template <int Door, typename F>
    void
    open(F &&f) {
        using namespace qb::io::async::tcp;
        if constexpr (Door == 1)
            connect<plain>(target, std::forward<F>(f), 2s);
        else if constexpr (Door == 2)
            connect<plain>(plain{}, target, std::forward<F>(f), 2s);
        else if constexpr (Door == 3)
            connect<plain>(endpoints(), std::string{"localhost"}, std::forward<F>(f), 2s);
        else if constexpr (Door == 4)
            connect<plain>(plain{}, endpoints(), std::string{"localhost"}, std::forward<F>(f), 2s);
#ifdef QB_HAS_SSL
        else if constexpr (Door == 5)
            starttls_connect<secure, declining>(target, std::forward<F>(f), 2s, false);
        else
            starttls_connect<secure, declining>(secure{}, target, std::forward<F>(f), 2s);
#endif
    }

    /// The loop pumped until `n` completions ran, five seconds at most.
    [[nodiscard]] static bool
    answered(int n = 1) {
        return qb::io::test::pump_until([n] { return counts.answers >= n; }, 5000ms);
    }

    template <int Door>
    void
    a_name_whose_scope_ended() {
        SCOPED_TRACE("door " + std::to_string(Door));
        counts              = {};
        const void *callers = nullptr;
        {
            Probe<socket_of<Door>> name;
            callers = &name;
            open<Door>(name);
            name.value = 0; // the copy was made at the call
        } // the scope of `name` ends here, before the answer
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_NE(counts.on, callers) << "the completion ran on the caller's object, whose scope had ended";
        EXPECT_EQ(counts.read, 41) << "the copy is not the callable the door was given";
        EXPECT_EQ(counts.copies, 1);
        EXPECT_EQ(counts.moves, 0);
    }

    template <int Door>
    void
    a_name_and_a_const_name() {
        SCOPED_TRACE("door " + std::to_string(Door));
        using S = socket_of<Door>;
        counts  = {};
        Probe<S> name;
        open<Door>(name);
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.copies, 1) << "a name is copied once";
        EXPECT_EQ(counts.moves, 0) << "and moved never";
        EXPECT_NE(counts.on, static_cast<const void *>(&name)) << "the caller's object was called";

        counts = {};
        const Probe<S> fixed{};
        open<Door>(fixed);
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.copies, 1) << "a const name is copied once";
        EXPECT_EQ(counts.moves, 0) << "and moved never";
        EXPECT_NE(counts.on, static_cast<const void *>(&fixed)) << "the caller's object was called";
        EXPECT_EQ(counts.answers, 1);
    }

    template <int Door>
    void
    a_temporary_and_a_moved_name() {
        SCOPED_TRACE("door " + std::to_string(Door));
        using S = socket_of<Door>;
        counts  = {};
        open<Door>(Changing<S>{});
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.copies, 0) << "a temporary was copied";
        EXPECT_EQ(counts.moves, 1) << "a temporary is moved in once";

        counts = {};
        Changing<S> name;
        open<Door>(std::move(name));
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.copies, 0) << "a callable handed over with std::move was copied";
        EXPECT_EQ(counts.moves, 1) << "a callable handed over with std::move is moved in once";

        counts = {};
        MoveOnly<S> pinned;
        open<Door>(std::move(pinned));
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.read, 7) << "what does not copy was not handed over whole";
    }

    template <int Door>
    void
    the_const_it_was_given_with() {
        SCOPED_TRACE("door " + std::to_string(Door));
        using S = socket_of<Door>;
        counts  = {};
        Both<S> name;
        open<Door>(name);
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.through, 1) << "a name that is not const answered as const";

        counts = {};
        const Both<S> fixed{};
        open<Door>(fixed);
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.through, 2) << "a const name's copy answered as an object that is not const";
        EXPECT_EQ(counts.copies, 1);

        counts = {};
        open<Door>(Both<S>{});
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.through, 1) << "a temporary answered as const";

        counts = {};
        open<Door>(std::move(name));
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.through, 1) << "a moved name answered as const";
        EXPECT_EQ(counts.moves, 1);

        counts = {};
        open<Door>(std::move(fixed)); // a const object cannot be moved from: one copy, const as it is
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.through, 2) << "a callable moved from a const name answered as an object that is not const";
        EXPECT_EQ(counts.copies, 1);
        EXPECT_EQ(counts.moves, 0);

        counts = {};
        Both<S> shared;
        open<Door>(std::ref(shared));
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.through, 1) << "std::ref of a name answered as const";

        counts = {};
        open<Door>(std::cref(shared));
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.through, 2) << "std::cref answered as an object that is not const";

        counts = {};
        ErrorAsConst<S> both_shapes;
        open<Door>(both_shapes);
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.through, 2) << "a completion that takes the error was called without it";
    }

    /// What a program writes for a name no door may own.
    template <int Door>
    void
    a_reference_wrapper() {
        SCOPED_TRACE("door " + std::to_string(Door));
        using S = socket_of<Door>;
        counts  = {};
        Changing<S> name;
        open<Door>(std::ref(name));
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.copies, 0);
        EXPECT_EQ(counts.moves, 0);
        EXPECT_EQ(name.own, 1) << "std::ref did not share the caller's object";
        EXPECT_EQ(counts.on, static_cast<const void *>(&name));

        counts = {};
        Derived<S> object;
        Base<S>   &base = object;
        open<Door>(std::ref(base));
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.read, 2) << "the derived class did not answer for a reference to its base";
        EXPECT_EQ(counts.copies, 0);

        counts = {};
        MoveOnly<S> pinned;
        open<Door>(std::ref(pinned));
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.on, static_cast<const void *>(&pinned));

        counts = {};
        Probe<S> seen;
        open<Door>(std::ref(seen));
        seen.value = 43; // after the call: a copy would not see it
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.read, 43) << "std::ref did not show what the program changed after the call";
    }

    template <int Door>
    void
    a_final_polymorphic_name() {
        SCOPED_TRACE("door " + std::to_string(Door));
        counts              = {};
        const void *callers = nullptr;
        {
            Sealed<socket_of<Door>> name;
            callers = &name;
            open<Door>(name);
        } // the scope of `name` ends here, before the answer
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_NE(counts.on, callers) << "a final class was kept by reference, and its scope had ended";
        EXPECT_EQ(counts.read, 3);
        EXPECT_EQ(counts.copies, 1);
    }

    template <int Door>
    void
    a_function() {
        SCOPED_TRACE("door " + std::to_string(Door));
        counts = {};
#ifdef QB_HAS_SSL
        if constexpr (Door > 4)
            open<Door>(on_secure);
        else
#endif
            open<Door>(on_plain);
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.answers, 1);
    }

    /// `run<Door>()` for each door this build has.
    template <typename Self, typename Case>
    static void
    at_each_door(Self &self, Case run) {
        run(self, std::integral_constant<int, 1>{});
        run(self, std::integral_constant<int, 2>{});
        run(self, std::integral_constant<int, 3>{});
        run(self, std::integral_constant<int, 4>{});
#ifdef QB_HAS_SSL
        run(self, std::integral_constant<int, 5>{});
        run(self, std::integral_constant<int, 6>{});
#endif
    }
};

} // namespace connect_callable_test

using connect_callable_test::ConnectCallable;
using connect_callable_test::counts;
using connect_callable_test::plain;

// ---------------------------------------------------------------------------
// A name
// ---------------------------------------------------------------------------

TEST_F(ConnectCallable, ANameWhoseScopeEndedIsAnsweredOnTheConnectorsCopy) {
    at_each_door(*this, [](ConnectCallable &self, auto door) { self.a_name_whose_scope_ended<decltype(door)::value>(); });
}

TEST_F(ConnectCallable, ANameIsCopiedOnceAndTheCallersObjectIsNotCalled) {
    at_each_door(*this, [](ConnectCallable &self, auto door) { self.a_name_and_a_const_name<decltype(door)::value>(); });
}

TEST_F(ConnectCallable, ACallableIsCalledWithTheConstItWasGivenWith) {
    at_each_door(*this, [](ConnectCallable &self, auto door) { self.the_const_it_was_given_with<decltype(door)::value>(); });
}

TEST_F(ConnectCallable, AFinalPolymorphicNameIsCopied) {
    at_each_door(*this, [](ConnectCallable &self, auto door) { self.a_final_polymorphic_name<decltype(door)::value>(); });
}

TEST_F(ConnectCallable, AFunctionGivenByItsNameAnswers) {
    at_each_door(*this, [](ConnectCallable &self, auto door) { self.a_function<decltype(door)::value>(); });
}

// ---------------------------------------------------------------------------
// A temporary, std::move, std::ref
// ---------------------------------------------------------------------------

TEST_F(ConnectCallable, ATemporaryAndAMovedNameAreMovedInOnce) {
    at_each_door(*this, [](ConnectCallable &self, auto door) { self.a_temporary_and_a_moved_name<decltype(door)::value>(); });
}

TEST_F(ConnectCallable, StdRefSharesTheCallersObject) {
    at_each_door(*this, [](ConnectCallable &self, auto door) { self.a_reference_wrapper<decltype(door)::value>(); });
}

// The programs 3.3.0 compiled with the name alone, as they are written now.
TEST_F(ConnectCallable, StdRefRestoresWhatANameNoDoorOwnsDid) {
    namespace t = connect_callable_test;
    using qb::io::async::tcp::connect;

    // a named closure that counts its answers, given again and again: one object sees them all
    auto step = [token = std::make_shared<std::string>(), calls = 0](plain &&) mutable {
        token->push_back(static_cast<char>('a' + calls++));
        counts.read = calls;
        ++counts.answers;
    };
    for (int n = 1; n <= 3; ++n) {
        connect<plain>(target, std::ref(step), 2s);
        ASSERT_TRUE(answered(n));
        EXPECT_EQ(counts.read, n) << "the closure's own count did not go on";
    }

    // a base that answers for the class derived from it
    t::Load load;
    connect<plain>(target, std::ref(static_cast<t::Step<t::Load> &>(load)), 2s);
    ASSERT_TRUE(answered(4));
    EXPECT_EQ(counts.read, 41);

    // a class that shares itself
    auto shared = std::make_shared<t::Shared>();
    connect<plain>(target, std::ref(*shared), 2s);
    ASSERT_TRUE(answered(5));
    EXPECT_EQ(counts.read, 2) << "the object that answered has no owner to share";
}

// ---------------------------------------------------------------------------
// The forms a callback connect took before
// ---------------------------------------------------------------------------

TEST_F(ConnectCallable, TheFormsACallbackConnectTookCompileAndAnswer) {
    namespace t = connect_callable_test;
    using qb::io::async::tcp::connect;
    int        seen      = 0;
    const auto count_one = [&seen] {
        ++seen;
        ++counts.answers;
    };

    // a std::function, as a temporary, moved, and shared
    connect<plain>(target, t::Erased{[count_one](plain &&) { count_one(); }}, 2s);
    t::Erased moved = [count_one](plain &&) {
        count_one();
    };
    connect<plain>(target, std::move(moved), 2s);
    t::Erased shared = [count_one](plain &&) {
        count_one();
    };
    connect<plain>(target, std::ref(shared), 2s);
    // a std::bind expression, as a temporary and by its name; a pointer to function by its name
    t::Receiver receiver;
    auto        bound = std::bind(&t::Receiver::done, &receiver, std::placeholders::_1);
    connect<plain>(target, std::bind(&t::Receiver::done, &receiver, std::placeholders::_1), 2s);
    connect<plain>(target, bound, 2s);
    void (*pointer)(plain &&) = &t::on_plain;
    connect<plain>(target, pointer, 2s);
    // a generic lambda; a closure by its name, by a const name; a mutable one handed over; an overloaded functor
    connect<plain>(target, [count_one](auto &&) { count_one(); }, 2s);
    connect<plain>(target, t::closure, 2s);
    const auto fixed = [count_one](plain &&) {
        count_one();
    };
    connect<plain>(target, fixed, 2s);
    auto counting = [&seen, calls = 0](plain &&) mutable {
        seen += ++calls; // its first call: one
        ++counts.answers;
    };
    connect<plain>(target, std::move(counting), 2s);
    connect<plain>(target, t::overloaded, 2s);
    // a closure that holds what does not copy, as a temporary; and the completion's second shape
    connect<plain>(
        target,
        [&seen, held = std::make_unique<int>(1)](plain &&) {
            seen += *held;
            ++counts.answers;
        },
        2s);
    connect<plain>(target, [count_one](plain &&, std::error_code const &) { count_one(); }, 2s);

    ASSERT_TRUE(answered(13)) << counts.answers << " of 13 completions ran";
    EXPECT_EQ(seen, 8);
    EXPECT_EQ(receiver.received, 2);
#if defined(__cpp_lib_move_only_function)
    connect<plain>(target, std::move_only_function<void(plain &&)>{[count_one](plain &&) { count_one(); }}, 2s);
    ASSERT_TRUE(answered(14));
#endif
}
