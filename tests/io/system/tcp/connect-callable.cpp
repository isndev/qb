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
 * @brief What a callback connect keeps of the completion it is given (Huly QB-1284).
 *
 * The six callback connects of qb/io/async/tcp/connector.h -- `connect<Socket>()` in four forms,
 * `starttls_connect<Socket, Negotiator>()` in two -- call their completion after they returned. Until 3.4 they kept a
 * callable given by its name as a reference: `auto cb = ...; connect<Socket>(uri, cb);`, the scope of `cb` ends, and
 * the completion called a dead object. They keep it now as `qb::detail::kept_callable_t` says
 * (qb/utility/type_traits.h). What is pinned, at each door:
 *  - a name whose scope ended before the answer is answered on the connector's own copy (the case a sanitizer build
 *    reads as a use of a dead object where the connector kept a reference);
 *  - a temporary, and a callable handed over with `std::move`, are moved in once and copied never;
 *  - a name is copied once and moved never, and the caller's object is not called; so is a `const` name;
 *  - a `const` name, and a callable moved from one -- of a polymorphic class too --, are called through the non-const
 *    call operator of a type that has both;
 *  - `std::ref(name)` shares the caller's object: no copy, and that object answers;
 *  - a name of a polymorphic class that is not `final` is kept by reference, and the derived class answers through a
 *    name of its base -- the case a copy turns red: the base's copy answers;
 *  - a name whose type does not copy and a volatile name are kept by reference; a polymorphic class that is `final`
 *    is copied;
 *  - a function is kept as a pointer to it;
 *  - the forms a callback connect took before -- a `std::function`, a `std::bind` expression, a generic lambda, a
 *    pointer to function, the two shapes of a completion -- compile and answer.
 * The types the rule keeps are read by the `static_assert`s below, with no run.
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
#include <qb/utility/type_traits.h>
#ifdef QB_HAS_SSL
#include <qb/io/tcp/ssl/socket.h>
#endif

#include "../../shared/coroutine_test_support.h"

using namespace std::chrono_literals;

// A named namespace: these types are handed to a framework template (qb/scripts/check-coro-fixture-linkage.py).
namespace connect_callable_test {

using plain = qb::io::tcp::socket;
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
    int                  through = 0;       ///< 1: a non-const call operator answered; 2: a const one
    const volatile void *on      = nullptr; ///< the object that answered last
};
Counts counts;

/// Copies and moves counted, and which object answers.
template <typename Socket>
struct Probe {
    int own = 0; ///< answers of this very object
    Probe() = default;
    Probe(Probe const &) noexcept {
        ++counts.copies;
    }
    Probe(Probe &&) noexcept {
        ++counts.moves;
    }
    void
    operator()(Socket &&) {
        ++own;
        counts.on = this;
        ++counts.answers;
    }
};

/// A type called through a const name: its one call operator is const.
template <typename Socket>
struct ConstProbe {
    mutable int own = 0;
    ConstProbe()    = default;
    ConstProbe(ConstProbe const &) noexcept {
        ++counts.copies;
    }
    ConstProbe(ConstProbe &&) noexcept {
        ++counts.moves;
    }
    void
    operator()(Socket &&) const {
        ++own;
        counts.on = this;
        ++counts.answers;
    }
};

/// A type with both call operators: `counts.through` says which one answered.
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

/// The same two call operators on a polymorphic class that is not final: moved from a const name it is a temporary
/// like any other, and loses its const like any other.
template <typename Socket>
struct VirtualBoth {
    VirtualBoth() = default;
    VirtualBoth(VirtualBoth const &) noexcept {
        ++counts.copies;
    }
    virtual ~VirtualBoth() = default;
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
    int                  own = 0;
    std::unique_ptr<int> pin = std::make_unique<int>(7);
    void
    operator()(Socket &&, std::error_code const &) {
        ++own;
        counts.on = this;
        ++counts.answers;
    }
};

/// A polymorphic class that is not final: a copy made through this name would be a `Base`, and answer as one.
template <typename Socket>
struct Base {
    int base_answers = 0;
    Base()           = default;
    Base(Base const &) noexcept {
        ++counts.copies;
    }
    virtual ~Base() = default;
    virtual void
    operator()(Socket &&) {
        ++base_answers;
        counts.on = this;
        ++counts.answers;
    }
};
template <typename Socket>
struct Derived : Base<Socket> {
    int derived_answers = 0;
    void
    operator()(Socket &&) override {
        ++derived_answers;
        counts.on = static_cast<Base<Socket> *>(this);
        ++counts.answers;
    }
};
/// A polymorphic class that is final: no copy of it can be a slice.
template <typename Socket>
struct Sealed final : Base<Socket> {
    void
    operator()(Socket &&) override {
        counts.on = static_cast<Base<Socket> *>(this);
        ++counts.answers;
    }
};

/// A type called through a volatile name: no copy can be made from one.
template <typename Socket>
struct Volatile {
    void
    operator()(Socket &&) volatile {
        counts.on = this;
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

/// A member a `std::bind` expression names.
struct Receiver {
    int received = 0;
    void
    done(plain &&) {
        ++received;
        ++counts.answers;
    }
};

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
        using S             = socket_of<Door>;
        counts              = {};
        const void *callers = nullptr;
        {
            Probe<S> name;
            callers = &name;
            open<Door>(name);
        } // the scope of `name` ends here, before the answer
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_NE(counts.on, callers) << "the completion ran on the caller's object, whose scope had ended";
        EXPECT_EQ(counts.copies, 1);
        EXPECT_EQ(counts.moves, 0);
    }

    template <int Door>
    void
    a_temporary_and_a_moved_name() {
        SCOPED_TRACE("door " + std::to_string(Door));
        using S = socket_of<Door>;
        counts  = {};
        open<Door>(Probe<S>{});
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.copies, 0) << "a temporary was copied";
        EXPECT_EQ(counts.moves, 1) << "a temporary is moved in once";

        counts = {};
        Probe<S> name;
        open<Door>(std::move(name));
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.copies, 0) << "a callable handed over with std::move was copied";
        EXPECT_EQ(counts.moves, 1) << "a callable handed over with std::move is moved in once";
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
        EXPECT_EQ(name.own, 0) << "the caller's object was called";
        EXPECT_NE(counts.on, static_cast<const void *>(&name));

        counts = {};
        const ConstProbe<S> fixed{};
        open<Door>(fixed);
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.copies, 1) << "a const name is copied once";
        EXPECT_EQ(counts.moves, 0) << "and moved never";
        EXPECT_EQ(fixed.own, 0) << "the caller's object was called";
    }

    template <int Door>
    void
    the_non_const_operator_answers() {
        SCOPED_TRACE("door " + std::to_string(Door));
        using S = socket_of<Door>;
        counts  = {};
        const Both<S> name{};
        open<Door>(name);
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.through, 1) << "a const name's copy answered through the const call operator";
        EXPECT_EQ(counts.copies, 1);

        counts = {};
        const Both<S> moved_from{};
        open<Door>(std::move(moved_from)); // a const object cannot be moved from: one copy, and no const on it
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.through, 1) << "a callable moved from a const name answered through the const call operator";
        EXPECT_EQ(counts.copies, 1);
        EXPECT_EQ(counts.moves, 0);

        counts = {};
        const VirtualBoth<S> open_class{};
        open<Door>(std::move(open_class)); // what is handed over with std::move is kept as a temporary, whatever its class
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.through, 1) << "a callable moved from a const name of a polymorphic class kept its const";
        EXPECT_EQ(counts.copies, 1);
    }

    template <int Door>
    void
    a_reference_wrapper() {
        SCOPED_TRACE("door " + std::to_string(Door));
        using S = socket_of<Door>;
        counts  = {};
        Probe<S> name;
        open<Door>(std::ref(name));
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.copies, 0);
        EXPECT_EQ(counts.moves, 0);
        EXPECT_EQ(name.own, 1) << "std::ref did not share the caller's object";
        EXPECT_EQ(counts.on, static_cast<const void *>(&name));
    }

    template <int Door>
    void
    a_name_of_a_polymorphic_base() {
        SCOPED_TRACE("door " + std::to_string(Door));
        using S = socket_of<Door>;
        counts  = {};
        Derived<S> object;
        Base<S>   &name = object;
        open<Door>(name);
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(object.derived_answers, 1) << "the derived class did not answer for a name of its base";
        EXPECT_EQ(object.base_answers, 0) << "a copy of the base answered";
        EXPECT_EQ(counts.copies, 0) << "a polymorphic class that is not final was copied through a name of its base";
        EXPECT_EQ(counts.on, static_cast<const void *>(&name));
    }

    template <int Door>
    void
    names_that_do_not_copy() {
        SCOPED_TRACE("door " + std::to_string(Door));
        using S = socket_of<Door>;
        counts  = {};
        MoveOnly<S> pinned;
        open<Door>(pinned);
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(pinned.own, 1) << "a name whose type does not copy is the caller's object";
        EXPECT_EQ(counts.on, static_cast<const void *>(&pinned));

        counts = {};
        volatile Volatile<S> shifting;
        open<Door>(shifting);
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_EQ(counts.on, static_cast<const volatile void *>(&shifting)) << "a volatile name is the caller's object";
    }

    template <int Door>
    void
    a_final_polymorphic_name() {
        SCOPED_TRACE("door " + std::to_string(Door));
        using S             = socket_of<Door>;
        counts              = {};
        const void *callers = nullptr;
        {
            Sealed<S> name;
            callers = static_cast<Base<S> *>(&name);
            open<Door>(name);
        } // the scope of `name` ends here, before the answer
        ASSERT_TRUE(answered()) << "the completion never ran";
        EXPECT_NE(counts.on, callers) << "a final class was kept by reference, and its scope had ended";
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

// ---------------------------------------------------------------------------
// The types the rule keeps
// ---------------------------------------------------------------------------

template <typename F, typename Kept>
inline constexpr bool keeps = std::is_same_v<qb::detail::kept_callable_t<F>, Kept>;

using P        = Probe<plain>;
using Function = void(plain &&);
using Erased   = std::function<void(plain &&)>;

// a temporary, or std::move(name): the type itself, moved in -- without its const when it has one
static_assert(keeps<P, P>);
static_assert(keeps<MoveOnly<plain>, MoveOnly<plain>>);
static_assert(keeps<Erased, Erased>);
static_assert(keeps<Function *, Function *>);
static_assert(keeps<std::reference_wrapper<P>, std::reference_wrapper<P>>);
static_assert(keeps<const P, P>);
static_assert(keeps<const Base<plain>, Base<plain>>);
// a name: an ordinary copy
static_assert(keeps<P &, P>);
static_assert(keeps<const P &, P>);
static_assert(keeps<Erased &, Erased>);
static_assert(keeps<Function *&, Function *>);
static_assert(keeps<std::reference_wrapper<P> &, std::reference_wrapper<P>>);
static_assert(keeps<Sealed<plain> &, Sealed<plain>>);
// a function: a pointer to it
static_assert(keeps<Function &, Function *>);
// a name whose type does not copy, a polymorphic class that is not final, a volatile name: the reference
static_assert(keeps<MoveOnly<plain> &, MoveOnly<plain> &>);
static_assert(keeps<Base<plain> &, Base<plain> &>);
static_assert(keeps<const Base<plain> &, const Base<plain> &>);
static_assert(keeps<Derived<plain> &, Derived<plain> &>);
static_assert(keeps<volatile Volatile<plain> &, volatile Volatile<plain> &>);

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

TEST_F(ConnectCallable, AConstNameAndACallableMovedFromOneAnswerThroughTheNonConstOperator) {
    at_each_door(*this, [](ConnectCallable &self, auto door) { self.the_non_const_operator_answers<decltype(door)::value>(); });
}

TEST_F(ConnectCallable, AFinalPolymorphicNameIsCopied) {
    at_each_door(*this, [](ConnectCallable &self, auto door) { self.a_final_polymorphic_name<decltype(door)::value>(); });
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

// ---------------------------------------------------------------------------
// The names kept by reference, and a function
// ---------------------------------------------------------------------------

// A door that kept a name by reference in 3.3.0 keeps the reference of a polymorphic class that is not final: a copy
// would be the base's, and the base would answer where the derived class did.
TEST_F(ConnectCallable, ANameOfAPolymorphicBaseIsAnsweredByTheDerivedClass) {
    at_each_door(*this, [](ConnectCallable &self, auto door) { self.a_name_of_a_polymorphic_base<decltype(door)::value>(); });
}

TEST_F(ConnectCallable, ANameThatDoesNotCopyAndAVolatileNameAreTheCallersObject) {
    at_each_door(*this, [](ConnectCallable &self, auto door) { self.names_that_do_not_copy<decltype(door)::value>(); });
}

TEST_F(ConnectCallable, AFunctionIsKeptAsAPointer) {
    at_each_door(*this, [](ConnectCallable &self, auto door) { self.a_function<decltype(door)::value>(); });
}

// ---------------------------------------------------------------------------
// The forms a callback connect took before
// ---------------------------------------------------------------------------

TEST_F(ConnectCallable, TheFormsACallbackConnectTookCompileAndAnswer) {
    using namespace qb::io::async::tcp;
    connect_callable_test::Receiver receiver;
    int                             seen = 0;

    // a std::function, as a temporary and by its name
    const auto count_one = [&seen] {
        ++seen;
        ++counts.answers;
    };
    connect<plain>(target, std::function<void(plain &&)>{[count_one](plain &&) { count_one(); }}, 2s);
    std::function<void(plain &&)> erased = [count_one](plain &&) {
        count_one();
    };
    connect<plain>(target, erased, 2s);
    // a std::bind expression, and a pointer to function by its name
    connect<plain>(target, std::bind(&connect_callable_test::Receiver::done, &receiver, std::placeholders::_1), 2s);
    void (*pointer)(plain &&) = &connect_callable_test::on_plain;
    connect<plain>(target, pointer, 2s);
    // a generic lambda, a mutable one by its name, a const one by its name
    connect<plain>(target, [count_one](auto &&) { count_one(); }, 2s);
    auto counting = [&seen, calls = 0](plain &&) mutable {
        seen += ++calls; // its first call: one
        ++counts.answers;
    };
    connect<plain>(target, counting, 2s);
    const auto fixed = [count_one](plain &&) {
        count_one();
    };
    connect<plain>(target, fixed, 2s);
    // a lambda that holds what does not copy, as a temporary; and the completion's second shape
    connect<plain>(
        target,
        [&seen, pin = std::make_unique<int>(1)](plain &&) {
            seen += *pin;
            ++counts.answers;
        },
        2s);
    connect<plain>(target, [count_one](plain &&, std::error_code const &) { count_one(); }, 2s);

    ASSERT_TRUE(answered(9)) << counts.answers << " of 9 completions ran";
    EXPECT_EQ(seen, 7);
    EXPECT_EQ(receiver.received, 1);
}
