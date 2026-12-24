/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/core/owned-callable.cpp
 * @brief A door that keeps a callable owns it, or does not compile (qb/utility/owned_callable.h, Huly QB-1284).
 *
 * What is pinned:
 *  - which callables a door may own, and by which clause it refuses the others, read by the `static_assert`s below: a
 *    temporary, a moved object, a function, a pointer and a `std::reference_wrapper` always; a name only where its copy
 *    is the same callable, so neither (a) a class that does not copy, (b) a polymorphic class that is not final, (c) a
 *    CRTP base, (d) a class that shares itself, nor (e) a callable a call changes. The message of each clause is a build
 *    contract: qb-io-test-unit-owned-callable-*;
 *  - that asking makes no class a program never made, and that the name of a class is read in this compiler's spelling;
 *  - the type a door keeps, and what it builds it from;
 *  - at a door written as the header says, and at one that hands its callable on: how often a callable is copied, which
 *    call operator answers -- the one that answered in 3.3.0 --, and that the copy is the whole callable.
 * The doors of qb-io that own their callable by this rule: qb-io-test-system-connect-callable.
 */

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <qb/utility/owned_callable.h>

using qb::detail::callable_refusal;

namespace {
/// A class whose name each compiler spells its own way: `(anonymous namespace)::`, `{anonymous}::`, `` `anonymous-namespace':: ``.
struct Unnamed {};
} // namespace

// A named namespace: these types are arguments of qb's templates.
namespace owned_callable_test {

/// What a door calls its callable with.
struct Answer {
    int value = 0;
};
struct Reason {};

/// What the callables tell, reset by each case.
struct Told {
    int copies  = 0;
    int moves   = 0;
    int calls   = 0;
    int read    = 0; ///< what the callable that answered last held
    int through = 0; ///< 1: a call operator that is not const answered; 2: a const one
};
Told told;

// ---------------------------------------------------------------------------
// The callables
// ---------------------------------------------------------------------------

inline auto closure = [](Answer &&) {
};
inline auto holds_a_value = [v = std::vector<int>{41}](Answer &&) {
    told.read = v.front();
};
inline auto counting = [calls = 0](Answer &&) mutable {
    told.read = ++calls;
};
inline auto mutable_without_a_capture = [](Answer &&) mutable {
    ++told.calls;
};
inline auto generic = [](auto &&) {
};
inline auto generic_any = [](auto &&...) {
};
inline auto generic_changing = [v = std::vector<int>{}](auto &&) mutable { // its body does not compile as const
    v.push_back(1);
};
inline auto holds_what_does_not_copy = [p = std::make_unique<int>(1)](Answer &&) {
    told.read = *p;
};
inline auto with_the_reason = [](Answer &&, Reason const &) {
};

template <typename... Fs>
struct Overloaded : Fs... {
    using Fs::operator()...;
};
template <typename... Fs>
Overloaded(Fs...) -> Overloaded<Fs...>;
inline auto overloaded          = Overloaded{[](Answer &&) {}, [](int) {}};
inline auto overloaded_changing = Overloaded{[calls = 0](Answer &&) mutable { told.read = ++calls; }, [](int) {}};

struct Receiver {
    int received = 0;
    void
    done(Answer &&) {
        ++received;
    }
};
inline Receiver receiver;
inline auto     bound          = std::bind(&Receiver::done, &receiver, std::placeholders::_1);
inline auto     bound_changing = std::bind([calls = 0](Answer &&) mutable { told.read = ++calls; }, std::placeholders::_1);

using Erased   = std::function<void(Answer &&)>;
using Function = void(Answer &&);
struct NamedErased : Erased {
    using Erased::Erased;
};

/// Both call operators, and copies and moves counted: `told.through` says which operator answered.
struct Both {
    int value = 41;
    Both()    = default;
    Both(Both const &from) noexcept
        : value(from.value) {
        ++told.copies;
    }
    Both(Both &&from) noexcept
        : value(from.value) {
        ++told.moves;
    }
    void
    operator()(Answer &&) {
        told.through = 1;
        told.read    = value;
    }
    void
    operator()(Answer &&) const {
        told.through = 2;
        told.read    = value;
    }
};
/// Changed by its call; and the same operator on a class that holds nothing.
struct Changing {
    int calls = 0;
    void
    operator()(Answer &&) {
        told.read = ++calls;
    }
};
struct Stateless {
    void
    operator()(Answer &&) {
        ++told.calls;
    }
};
/// The answer alone as const; with the reason, as an object that is not.
struct ReasonAsNonConst {
    int reasons = 0;
    void
    operator()(Answer &&, Reason const &) {
        ++reasons;
    }
    void
    operator()(Answer &&) const {}
};

/// What the classes below share: a call operator that is const, so that their copy alone is asked.
struct Answers {
    void
    operator()(Answer &&) const {
        ++told.calls;
    }
};
struct Pinned : Answers {
    Pinned()               = default;
    Pinned(Pinned const &) = delete;
};
struct MoveOnly : Answers {
    std::unique_ptr<int> held = std::make_unique<int>(41);
};
class PrivateCopy : public Answers {
    PrivateCopy(PrivateCopy const &) = default;

public:
    PrivateCopy() = default;
};
struct ExplicitCopy : Answers {
    ExplicitCopy() = default;
    explicit ExplicitCopy(ExplicitCopy const &)
        : Answers() {}
};
/// Copies from an object that is not const only; and from both, saying from which.
struct CopiesFromNonConst {
    int value            = 41;
    CopiesFromNonConst() = default;
    CopiesFromNonConst(CopiesFromNonConst &from)
        : value(from.value) {}
    void
    operator()(Answer &&) const {
        told.read = value;
    }
};
struct CopiesFromEither {
    int from           = 0;
    CopiesFromEither() = default;
    CopiesFromEither(CopiesFromEither &)
        : from(1) {}
    CopiesFromEither(CopiesFromEither const &)
        : from(2) {}
    void
    operator()(Answer &&) const {
        told.read = from;
    }
};
/// Its constructor template takes any callable, its own type too: std::is_constructible says a name of it copies.
struct Greedy {
    std::shared_ptr<int> held;
    template <typename F>
    explicit Greedy(F &&)
        : held(std::make_shared<int>(1)) {}
    void
    operator()(Answer &&) const {
        told.read = *held;
    }
};
struct GreedyMoveOnly : Answers {
    std::unique_ptr<int> held;
    template <typename F>
    explicit GreedyMoveOnly(F &&)
        : held(std::make_unique<int>(1)) {}
    GreedyMoveOnly(GreedyMoveOnly &&) = default;
};
/// Copies from an object that is not const only; its constructor template takes a const one, and all else, implicitly.
struct GreedyFromNonConst : Answers {
    std::shared_ptr<int> held;
    GreedyFromNonConst(GreedyFromNonConst &from)
        : Answers()
        , held(from.held) {}
    template <typename F>
    GreedyFromNonConst(F &&) {}
};
/// An aggregate: `Aggregate(name)` in parentheses may initialise its base from the name, and nothing else.
struct Part {
    int id = 0;
};
struct Aggregate : Part {
    std::vector<int> values{1};
    void
    operator()(Answer &&) const {
        told.read = values.front();
    }
};
struct AggregateNoConstCopy : Part {
    CopiesFromNonConst part;
    void
    operator()(Answer &&) const {}
};

struct Polymorphic {
    virtual ~Polymorphic() = default;
    virtual void
    operator()(Answer &&) const {
        told.read = 1;
    }
};
struct PolymorphicMoveOnly : Polymorphic {
    std::unique_ptr<int> held;
};
struct Abstract {
    virtual ~Abstract()                      = default;
    virtual void operator()(Answer &&) const = 0;
};
struct Sealed final : Polymorphic {
    void
    operator()(Answer &&) const override {
        told.read = 2;
    }
};

/// A CRTP base that answers for the class derived from it; and the forms of one the rule reads.
template <typename D>
struct Step {
    void
    operator()(Answer &&) const {
        static_cast<D const &>(*this).done();
    }
};
struct Load : Step<Load> {
    int more[4]{1, 2, 3, 41};
    void
    done() const {
        told.read = more[3];
    }
};
struct LoadPrivate : private Step<LoadPrivate> {};
template <typename D>
struct MoveOnlyStep : Answers {
    std::unique_ptr<int> held;
};
struct LoadMoveOnly : MoveOnlyStep<LoadMoveOnly> {};
template <typename D, typename Other>
struct TwoTypes : Answers {};
struct LoadFirst : TwoTypes<LoadFirst, int> {};
struct LoadSecond : TwoTypes<int, LoadSecond> {};
template <typename One, typename Two, typename D>
struct ThreeTypes : Answers {};
struct LoadThird : ThreeTypes<int, char, LoadThird> {};
template <typename D, int N>
struct ThenAValue : Answers {};
struct LoadThenAValue : ThenAValue<LoadThenAValue, 3> {};
template <typename D, auto... V>
struct ThenAnyValues : Answers {};
struct LoadThenAnyValues : ThenAnyValues<LoadThenAnyValues, 3, 'c'> {};
struct LoadThenNoValue : ThenAnyValues<LoadThenNoValue> {};
template <typename D, typename Other, int N>
struct TwoThenAValue : Answers {};
struct LoadFirstThenAValue : TwoThenAValue<LoadFirstThenAValue, int, 3> {};
struct LoadSecondThenAValue : TwoThenAValue<int, LoadSecondThenAValue, 3> {};
template <int N, typename D>
struct AfterAValue : Answers {};
struct LoadAfterAValue : AfterAValue<3, LoadAfterAValue> {};
template <int N, typename Other, typename D>
struct AfterAValueAndAType : Answers {};
struct LoadAfterBoth : AfterAValueAndAType<3, int, LoadAfterBoth> {};
template <typename>
struct Policy {};
template <typename D, template <typename> class P>
struct ThenATemplate : Answers {};
struct LoadThenATemplate : ThenATemplate<LoadThenATemplate, Policy> {};
/// No CRTP: a type and values of it. A pattern of one value, then a pack of them, ended cl on this class.
template <typename T, T... V>
struct Accepts : Answers {};

/// Arguments a program never completes: a class declared only, a template nobody may make, a class in one.
struct Row;
template <typename T>
struct Never {
    static_assert(sizeof(T) == 0, "a tag only");
};
template <typename T>
struct Outer {
    struct Inner {
        static_assert(sizeof(T) == 0, "a tag only");
    };
};
#if defined(__has_cpp_attribute) && __has_cpp_attribute(clang::preferred_name)
/// The same, of templates that give their specialization another name: Clang writes it in place of the template's, and it
/// holds no '<'. libc++ names std::string so. The rows write the template and its arguments, `Preferred<int, char, int>`:
/// the specialization takes the name where it is written after the attribute, never through the alias alone. Three types,
/// and two values: one or two types are read as a type or two and no value, one value as a value and no type.
template <typename T, typename, typename>
struct Preferred;
using PreferredName = Preferred<int, char, int>;
template <typename T, typename, typename>
struct [[clang::preferred_name(PreferredName)]] Preferred {
    static_assert(sizeof(T) == 0, "a tag only");
};
template <typename T, int N>
struct PreferredThenAValue;
using PreferredThenAValueName = PreferredThenAValue<int, 3>;
template <typename T, int N>
struct [[clang::preferred_name(PreferredThenAValueName)]] PreferredThenAValue {
    static_assert(sizeof(T) == 0, "a tag only");
};
template <typename T, typename Other, int N>
struct PreferredTwoThenAValue;
using PreferredTwoThenAValueName = PreferredTwoThenAValue<int, char, 3>;
template <typename T, typename Other, int N>
struct [[clang::preferred_name(PreferredTwoThenAValueName)]] PreferredTwoThenAValue {
    static_assert(sizeof(T) == 0, "a tag only");
};
template <int N, typename T>
struct PreferredAfterAValue;
using PreferredAfterAValueName = PreferredAfterAValue<3, int>;
template <int N, typename T>
struct [[clang::preferred_name(PreferredAfterAValueName)]] PreferredAfterAValue {
    static_assert(sizeof(T) == 0, "a tag only");
};
template <typename T, template <typename> class P>
struct PreferredThenATemplate;
using PreferredThenATemplateName = PreferredThenATemplate<int, Policy>;
template <typename T, template <typename> class P>
struct [[clang::preferred_name(PreferredThenATemplateName)]] PreferredThenATemplate {
    static_assert(sizeof(T) == 0, "a tag only");
};
template <int N, int>
struct PreferredOfValues;
using PreferredOfValuesName = PreferredOfValues<3, 4>;
template <int N, int>
struct [[clang::preferred_name(PreferredOfValuesName)]] PreferredOfValues {
    static_assert(N == 0, "a tag only");
};
template <typename T>
struct PreferredOuter;
using PreferredOuterName = PreferredOuter<int>;
template <typename T>
struct [[clang::preferred_name(PreferredOuterName)]] PreferredOuter {
    struct Inner {
        static_assert(sizeof(T) == 0, "a tag only");
    };
};
#endif
template <typename Tag>
struct Tagged {
    int value = 41;
    void
    operator()(Answer &&) const {
        told.read = value;
    }
};

struct Shared : std::enable_shared_from_this<Shared> {
    void
    operator()(Answer &&) const {
        told.read = weak_from_this().expired() ? 1 : 2;
    }
};
struct SharedChanging : std::enable_shared_from_this<SharedChanging> {
    int calls = 0;
    void
    operator()(Answer &&) {
        ++calls;
    }
};

// ---------------------------------------------------------------------------
// Which callables a door may own
// ---------------------------------------------------------------------------

/// Whether a door that calls with the answer, with the reason too, may own a callable given as `F`; and why it may not.
template <typename F>
inline constexpr bool owned = qb::detail::ownable_callable<F, Answer &&>;
template <typename F>
inline constexpr bool owned_with_the_reason = qb::detail::ownable_callable<F, Answer &&, Reason const &>;
template <typename F, callable_refusal Why>
inline constexpr bool refused = !owned<F> && qb::detail::refusal_of_callable<F, Answer &&> == Why;

// A closure: by its name when a call does not change it; as a temporary, or moved, always.
static_assert(owned<decltype(closure) &> && owned<decltype(closure) const &> && owned<decltype(closure)>);
static_assert(owned<decltype(holds_a_value) &> && owned<decltype(generic) &> && owned_with_the_reason<decltype(generic_any) &>);
static_assert(owned<decltype(counting)> && owned<decltype(generic_changing)> && owned<decltype(holds_what_does_not_copy)>);
static_assert(owned<decltype(overloaded) &> && owned<decltype(overloaded_changing)>);
// No object of a class: a function, a pointer to one, to a member. A std::reference_wrapper, whatever it refers to.
static_assert(owned<Function &> && owned<Function *> && owned<Function *&> && owned<Function *const &>
              && owned<void (Receiver::*&)(Answer &&)>);
static_assert(owned<std::reference_wrapper<Changing>> && owned<std::reference_wrapper<Changing> &>);
static_assert(owned_with_the_reason<std::reference_wrapper<Changing> &>); // which takes no reason: the call the door makes says so
static_assert(owned<std::reference_wrapper<Polymorphic>> && owned<std::reference_wrapper<Erased>> && owned<std::reference_wrapper<Pinned>>);

// (a) a name that does not copy: deleted, private, a member's, a capture's, from a const name, a volatile name
static_assert(refused<Pinned &, callable_refusal::does_not_copy> && refused<PrivateCopy &, callable_refusal::does_not_copy>);
static_assert(refused<MoveOnly &, callable_refusal::does_not_copy> && owned<MoveOnly>);
static_assert(refused<decltype(holds_what_does_not_copy) &, callable_refusal::does_not_copy>);
static_assert(owned<CopiesFromNonConst &> && refused<CopiesFromNonConst const &, callable_refusal::does_not_copy>);
static_assert(refused<Both volatile &, callable_refusal::does_not_copy>);
static_assert(owned<ExplicitCopy &> && owned<ExplicitCopy const &>);
// (a) a constructor template that takes the name, an aggregate's initialisation in parentheses: neither is a copy
static_assert(owned<Greedy &> && owned<Greedy const &> && refused<GreedyMoveOnly &, callable_refusal::does_not_copy> && owned<GreedyMoveOnly>);
static_assert(owned<GreedyFromNonConst &> && refused<GreedyFromNonConst const &, callable_refusal::does_not_copy>);
static_assert(owned<Aggregate &> && owned<Aggregate const &> && owned<AggregateNoConstCopy &>);
static_assert(refused<AggregateNoConstCopy const &, callable_refusal::does_not_copy>);

// (b) a polymorphic class that is not final
static_assert(refused<Polymorphic &, callable_refusal::of_a_polymorphic_class>
              && refused<Polymorphic const &, callable_refusal::of_a_polymorphic_class>);
static_assert(owned<Polymorphic> && owned<Sealed &> && owned<Sealed const &>);

// (c) a CRTP base; the whole object by its own name is none
template <typename F>
inline constexpr bool crtp_base = refused<F, callable_refusal::is_a_crtp_base>;
static_assert(crtp_base<Step<Load> &> && crtp_base<Step<Load> const &> && crtp_base<Step<LoadPrivate> &> && owned<Step<Load>> && owned<Load &>);
static_assert(crtp_base<TwoTypes<LoadFirst, int> &> && crtp_base<TwoTypes<int, LoadSecond> &> && crtp_base<ThreeTypes<int, char, LoadThird> &>);
static_assert(crtp_base<ThenAValue<LoadThenAValue, 3> &> && crtp_base<ThenAnyValues<LoadThenAnyValues, 3, 'c'> &>);
static_assert(crtp_base<ThenAnyValues<LoadThenNoValue> &>);
static_assert(crtp_base<TwoThenAValue<LoadFirstThenAValue, int, 3> &> && crtp_base<TwoThenAValue<int, LoadSecondThenAValue, 3> &>);
static_assert(crtp_base<AfterAValue<3, LoadAfterAValue> &> && crtp_base<AfterAValueAndAType<3, int, LoadAfterBoth> &>);
static_assert(crtp_base<ThenATemplate<LoadThenATemplate, Policy> &>);
static_assert(owned<Accepts<int, 1, 2> &> && owned<Accepts<int> &>);
// (c) asks no class to be made that the program never made
static_assert(owned<Tagged<Row> &> && owned<Tagged<Never<int>> &> && owned<Tagged<Outer<int>::Inner> &> && owned<Tagged<std::optional<Row>> &>);
static_assert(owned<Tagged<std::array<Row, 3>> &> && owned<Tagged<std::vector<Row>> &> && owned<Tagged<void> &> && owned<Tagged<Load> &>);
static_assert(owned<ThenAValue<Never<int>, 3> &> && owned<AfterAValue<3, Never<int>> &> && owned<ThenATemplate<Never<int>, Policy> &>);
static_assert(owned<TwoThenAValue<Never<int>, Row, 3> &>);
#if defined(__has_cpp_attribute) && __has_cpp_attribute(clang::preferred_name)
static_assert(owned<Tagged<Preferred<int, char, int>> &> && owned<Tagged<Preferred<int, char, int> const> &>);
static_assert(owned<Tagged<PreferredThenAValue<int, 3>> &> && owned<Tagged<PreferredTwoThenAValue<int, char, 3>> &>);
static_assert(owned<Tagged<PreferredAfterAValue<3, int>> &> && owned<Tagged<PreferredThenATemplate<int, Policy>> &>);
static_assert(owned<Tagged<PreferredOfValues<3, 4>> &>);
static_assert(owned<Tagged<PreferredOuter<int>::Inner> &>);
#endif

// (d) a class that shares itself
static_assert(refused<Shared &, callable_refusal::shares_itself> && refused<Shared const &, callable_refusal::shares_itself> && owned<Shared>);

// A name refused by one of (b), (c), (d) and by (a) or (e) too is refused by the first: std::move, which the messages of
// (a) and (e) propose, would take the base alone, or make an object without an owner.
static_assert(refused<Abstract &, callable_refusal::of_a_polymorphic_class>);
static_assert(refused<PolymorphicMoveOnly &, callable_refusal::of_a_polymorphic_class>);
static_assert(crtp_base<MoveOnlyStep<LoadMoveOnly> &> && refused<SharedChanging &, callable_refusal::shares_itself>);

// (e) changed by its call: a mutable closure, an operator that is not const, a std::function, a std::bind expression of a closure
template <typename F>
inline constexpr bool changed = refused<F, callable_refusal::changed_by_its_call>;
static_assert(changed<decltype(counting) &> && changed<decltype(generic_changing) &> && changed<decltype(overloaded_changing) &>);
static_assert(changed<Changing &> && owned<Changing>);
static_assert(changed<Erased &> && changed<Erased const &> && changed<NamedErased &> && owned<Erased>);
static_assert(owned<decltype(bound) &> && changed<decltype(bound_changing) &> && owned<decltype(bound_changing)>);
// (e) nothing in it a call could change
static_assert(owned<Stateless &> && owned<decltype(mutable_without_a_capture) &>);
// (e) is asked with the arguments of the call the door makes
static_assert(owned_with_the_reason<decltype(with_the_reason) &> && owned<ReasonAsNonConst &> && !owned_with_the_reason<ReasonAsNonConst &>);
#if defined(__cpp_lib_move_only_function)
static_assert(refused<std::move_only_function<void(Answer &&)> &, callable_refusal::does_not_copy>
              && owned<std::move_only_function<void(Answer &&)>>);
#endif

// Asked before a class is complete, and after: one answer, and no compiler minds.
struct Later;
static_assert(owned<Tagged<Later> &>);
struct Later {};
static_assert(sizeof(Later) != 0 && owned<Tagged<Later> &> && owned<Tagged<Later> const &>);

// Whether a template made a class: by its shape, whatever name its library gives it; else by its name in this compiler's
// spelling, with a '<' where a template made its scope, and in no other -- but in a closure's, which cl and g++ spell with
// one: nothing is derived from the callable it is an argument of.
static_assert(!qb::detail::made_by_a_template<Load>() && !qb::detail::made_by_a_template<Unnamed>() && !qb::detail::made_by_a_template<Row>());
static_assert(qb::detail::made_by_a_template<Step<Load>>() && qb::detail::made_by_a_template<Never<int>>());
static_assert(qb::detail::made_by_a_template<Outer<int>::Inner>());
static_assert(qb::detail::made_by_a_template<std::string>() && qb::detail::made_by_a_template<std::string const>()
              && qb::detail::made_by_a_template<std::string_view>());
static_assert(owned<Tagged<decltype(closure)> &> && owned<Tagged<Unnamed> &>);

// ---------------------------------------------------------------------------
// What a door keeps, and what it builds it from
// ---------------------------------------------------------------------------

template <typename F, typename Kept>
inline constexpr bool keeps = std::is_same_v<qb::detail::owned_callable_t<F>, Kept>;
static_assert(keeps<Both, Both> && keeps<Both &, Both> && keeps<Both const &, Both const> && keeps<Both const, Both const>);
static_assert(keeps<std::reference_wrapper<Erased> &, std::reference_wrapper<Erased>>);
static_assert(keeps<Function &, Function &> && keeps<Function *&, Function *>);

template <typename F, typename Kept>
inline constexpr bool hands = std::is_same_v<qb::detail::handed_callable_t<F>, Kept>;
static_assert(hands<Both, Both> && hands<Both &, Both> && hands<Both const &, qb::detail::called_as_const<Both>>);
static_assert(hands<Function &, Function &> && hands<std::reference_wrapper<Both> &, std::reference_wrapper<Both>>);
static_assert(std::is_invocable_v<qb::detail::called_as_const<Both> &, Answer &&>
              && !std::is_invocable_v<qb::detail::called_as_const<Both> &, int>);

template <typename F, typename From>
inline constexpr bool built_from = std::is_same_v<decltype(qb::detail::to_own<F>(std::declval<std::remove_reference_t<F> &>())), From>;
static_assert(built_from<Both, Both &&> && built_from<Both &, Both const &> && built_from<Both const &, Both const &>);
static_assert(built_from<CopiesFromNonConst &, CopiesFromNonConst &> && built_from<Function &, Function &>);

/// A door written as the header says; and one that hands its callable on to another holder before the call.
template <typename F>
class Holder {
    static_assert(qb::detail::owns_callable<F, Answer &&>::value);
    qb::detail::owned_callable_t<F> func_;

public:
    explicit Holder(F &&func)
        : func_(qb::detail::to_own<F>(func)) {}
    void
    call() {
        func_(Answer{});
    }
};
template <typename F>
void
door(F &&func) {
    Holder<F>(std::forward<F>(func)).call();
}

template <typename Handed>
class Last {
    Handed func_;

public:
    explicit Last(Handed &&func)
        : func_(std::forward<Handed>(func)) {}
    void
    call() {
        func_(Answer{});
    }
};
template <typename F>
class First {
    static_assert(qb::detail::owns_callable<F, Answer &&>::value);
    using handed = qb::detail::handed_callable_t<F>;
    handed func_;

public:
    explicit First(F &&func)
        : func_(qb::detail::to_own<F>(func)) {}
    void
    call() {
        Last<handed>(std::forward<handed>(func_)).call();
    }
};
template <typename F>
void
door_that_hands_on(F &&func) {
    First<F>(std::forward<F>(func)).call();
}

class OwnedCallable : public ::testing::Test {
public:
    void
    SetUp() override {
        told = {};
    }
};

void
a_function(Answer &&) {
    told.read = 7;
}

} // namespace owned_callable_test

namespace t = owned_callable_test;
using t::told;
using OwnedCallable = t::OwnedCallable;

// The call operator that answers is the one that answered in 3.3.0, for each way a callable is given.
TEST_F(OwnedCallable, TheCallOperatorIsTheOneTheCallableWasGivenWith) {
    t::Both       name;
    t::Both const fixed;
    struct Row {
        char const *given;
        void (*open)(t::Both &, t::Both const &);
        int through, copies, moves;
    };
    Row const rows[] = {
        {"a name", [](t::Both &n, t::Both const &) { t::door(n); }, 1, 1, 0},
        {"a const name", [](t::Both &, t::Both const &f) { t::door(f); }, 2, 1, 0},
        {"a temporary", [](t::Both &, t::Both const &) { t::door(t::Both{}); }, 1, 0, 1},
        {"a moved name", [](t::Both &n, t::Both const &) { t::door(std::move(n)); }, 1, 0, 1},
        {"a moved const name", [](t::Both &, t::Both const &f) { t::door(std::move(f)); }, 2, 1, 0},
        {"std::ref", [](t::Both &n, t::Both const &) { t::door(std::ref(n)); }, 1, 0, 0},
        {"std::cref", [](t::Both &n, t::Both const &) { t::door(std::cref(n)); }, 2, 0, 0},
        {"std::ref of a const name", [](t::Both &, t::Both const &f) { t::door(std::ref(f)); }, 2, 0, 0},
    };
    for (auto const &row : rows) {
        told = {};
        row.open(name, fixed);
        EXPECT_EQ(told.through, row.through) << row.given;
        EXPECT_EQ(told.copies, row.copies) << row.given;
        EXPECT_EQ(told.moves, row.moves) << row.given;
        EXPECT_EQ(told.read, 41) << row.given;
    }
}

// A door that hands its callable on copies a const name once, and the last holder still calls it as const.
TEST_F(OwnedCallable, AConstNameHandedOnIsCopiedOnceAndCalledAsConst) {
    t::Both const fixed;
    t::door_that_hands_on(fixed);
    EXPECT_EQ(told.through, 2) << "the const of the name was lost at the second holder";
    EXPECT_EQ(told.copies, 1) << "a const name was copied again at the second holder";
    EXPECT_EQ(told.moves, 1);

    told = {};
    t::Both name;
    t::door_that_hands_on(name);
    EXPECT_EQ(told.through, 1);
    EXPECT_EQ(told.copies, 1);
    EXPECT_EQ(told.moves, 1);

    told = {};
    t::door_that_hands_on(t::Both{});
    EXPECT_EQ(told.through, 1);
    EXPECT_EQ(told.copies, 0);
    EXPECT_EQ(told.moves, 2);

    told = {};
    t::door_that_hands_on(t::a_function);
    EXPECT_EQ(told.read, 7);
}

// The copy is the class's own copy, whole: not what its constructor template makes of the name, not the part of an
// aggregate that parentheses initialise, not the base of the object.
TEST_F(OwnedCallable, TheCopyIsTheWholeCallable) {
    t::Greedy greedy{0};
    *greedy.held = 41;
    t::door(greedy);
    EXPECT_EQ(told.read, 41) << "the constructor template made another callable from the name";

    t::CopiesFromEither either;
    t::door(either);
    EXPECT_EQ(told.read, 2) << "a name is copied from a const view of it where its class copies from one";

    t::CopiesFromNonConst from_non_const;
    t::door(from_non_const);
    EXPECT_EQ(told.read, 41);

    told = {};
    t::Aggregate aggregate;
    aggregate.values = {41};
    t::door(aggregate);
    EXPECT_EQ(told.read, 41) << "the copy of an aggregate is a part of it";

    told = {};
    t::Load load;
    t::door(load);
    EXPECT_EQ(told.read, 41) << "the copy is the base alone";

    told = {};
    t::Tagged<std::optional<t::Row>> of_a_row;
    t::door(of_a_row);
    EXPECT_EQ(told.read, 41);
}

// What a program writes for a name no door may own, and what 3.3.0 took and is taken still.
TEST_F(OwnedCallable, StdRefSharesWhatNoDoorMayOwnAndACallableWithoutStateIsTaken) {
    t::Changing counter;
    t::door(std::ref(counter));
    t::door(std::ref(counter));
    EXPECT_EQ(counter.calls, 2) << "std::ref did not share the caller's object";
    t::door(std::move(counter));
    EXPECT_EQ(told.read, 3) << "std::move did not hand the callable over whole";

    t::Load load;
    t::door(std::ref(static_cast<t::Step<t::Load> &>(load)));
    EXPECT_EQ(told.read, 41);

    auto shared = std::make_shared<t::Shared>();
    t::door(std::ref(*shared));
    EXPECT_EQ(told.read, 2) << "the object that answered has no owner to share";

    told = {};
    t::Stateless stateless;
    t::door(stateless);
    t::door(t::mutable_without_a_capture);
    EXPECT_EQ(told.calls, 2);
}

// A class declared in a function is read as any other: its name holds the function's, and here no '<'.
TEST_F(OwnedCallable, AClassDeclaredInAFunctionIsRead) {
    struct Local : t::Step<Local> {
        void
        done() const {
            told.read = 41;
        }
    };
    static_assert(!qb::detail::made_by_a_template<Local>());
    static_assert(t::crtp_base<t::Step<Local> &> && t::owned<Local &> && t::owned<t::Tagged<Local> &>);
    Local local;
    t::door(local);
    EXPECT_EQ(told.read, 41);
}
