/**
 * @file qb/utility/owned_callable.h
 * @brief A callable that a door of qb, or of one of its modules, keeps to call it after the call that took it has returned.
 *
 * The rule is written here alone (since 3.4, Huly QB-1284): a module includes this header and uses these names.
 *
 * The door OWNS the callable, or refuses to compile: a reference is never kept in silence. A temporary and a moved object
 * are moved in, a name is copied, `std::ref(name)` shares the caller's own. A door that referred to a name in 3.3.0 takes
 * one only where its copy is the same callable, (a) to (e) below, and otherwise says what to write:
 * @code
 * template <typename F, typename Arg> // F as the door deduced it: Cb, Cb &, const Cb &
 * class holder {
 *     static_assert(qb::detail::owns_callable<F, Arg &&>::value); // the arguments of the call it will make
 *     qb::detail::owned_callable_t<F> func_;
 *
 * public:
 *     explicit holder(F &&func)
 *         : func_(qb::detail::to_own<F>(func)) {}
 *     void
 *     call(Arg arg) {
 *         func_(std::move(arg));
 *     }
 * };
 * @endcode
 * A door that hands the callable on to another holder keeps a `qb::detail::handed_callable_t<F>`, built from the same
 * `to_own<F>(func)`: a const name is copied once, not at each hand.
 *
 * What no trait can see is copied, as `std::thread` copies it. `std::ref(name)` is the remedy there too:
 *  - a class written by hand with a `mutable` member, or with two call operators, const and not;
 *  - an object that HOLDS a `std::function`, or an object of the line above: a closure's capture, a member, one base of
 *    several, a private base, what `std::bind_front` was given;
 *  - a closure that takes itself, `[n = 0](this auto &&self, ...) -> void`;
 *  - a class that shares itself, but whose `weak_from_this()` the door cannot call: a private base, two such bases;
 *  - the base of an object, outside the CRTP patterns read below: a template that mixes types, values and templates in
 *    another order, or (Clang) takes a reference as a value, or a value of a type another argument names; a class that
 *    is no template between the two; a derived class that is made by a template, declared in a function whose name holds
 *    a '<', or still incomplete where the door is instantiated.
 * And a copy does not see what the program changes in its own object after the call: `std::ref(name)` does.
 *
 * No class is made to be asked: the class arguments of the callable's own class are read as they stand. One exception,
 * with Clang: an argument whose template gives it another name (`[[clang::preferred_name]]`) and takes its own arguments
 * in none of the orders read below is completed.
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
 * @ingroup Utility
 */

#ifndef QB_UTILITY_OWNED_CALLABLE_H
#define QB_UTILITY_OWNED_CALLABLE_H
#include <functional>
#include <string_view>
#include <type_traits>
#include <utility>

namespace qb::detail {

/**
 * @brief What a door keeps of a callable deduced as @p F: the object, with the const it was given with -- a const name is
 *        called const --; a function given by its name stays the reference to that function, which has no end.
 */
template <typename F>
using owned_callable_t = std::conditional_t<std::is_function_v<std::remove_reference_t<F>>, F, std::remove_reference_t<F>>;

template <typename T>
inline constexpr bool is_reference_wrapper = false;
template <typename T>
inline constexpr bool is_reference_wrapper<std::reference_wrapper<T>> = true;

/// Whether @p F is an object of a class given by its name. A function, a pointer and a std::reference_wrapper are not.
template <typename F>
inline constexpr bool named_callable = std::is_lvalue_reference_v<F> && !is_reference_wrapper<std::remove_cvref_t<F>>
                                       && (std::is_class_v<std::remove_cvref_t<F>> || std::is_union_v<std::remove_cvref_t<F>>);

/// A class the compiler writes the copy constructor of: it copies `callable` by a copy constructor of T's -- from a const
/// one where T has such a constructor --, never by a constructor template of T's that takes anything, nor by an
/// aggregate's initialisation in parentheses, which std::is_constructible takes for a copy of T.
template <typename T>
struct callable_copy {
    callable_copy() = delete; // not an aggregate itself
    T callable;
};

template <typename T>
inline constexpr bool copies_from_const = false;
template <typename T>
requires(std::is_object_v<T> && !std::is_abstract_v<T>)
inline constexpr bool copies_from_const<T> = std::is_constructible_v<callable_copy<T>, callable_copy<T> const &>;

/// (a) The name can be copied, from a const view of it first. No volatile one: something else changes the object it names.
template <typename F, typename T>
inline constexpr bool copies_a_name_of = false;
template <typename T>
requires(!std::is_abstract_v<T>)
inline constexpr bool copies_a_name_of<T &, T> = copies_from_const<T> || std::is_constructible_v<callable_copy<T>, callable_copy<T> &>;
template <typename T>
inline constexpr bool copies_a_name_of<T const &, T> = copies_from_const<T>;
template <typename F>
inline constexpr bool copies_its_name = copies_a_name_of<F, std::remove_cvref_t<F>>;

/// (b) No other class can stand behind the name: a copy through the name of a polymorphic base would be the base alone.
template <typename T>
inline constexpr bool names_its_own_class = !std::is_polymorphic_v<T> || std::is_final_v<T>;

/// Whether the class @p D is a specialization of a class template, by its shape: types alone; one type, or two, then
/// values; a value, then types; a type, then a template; values alone. The four compilers read these alike. The values
/// stand in one pack: on a pattern `<typename, auto, auto...>`, Microsoft's compiler stops with an internal error (C1001)
/// when it is given a class of `<typename T, T...>`. Each pattern is a variable template of its own, so that none is a
/// rival of another.
template <typename D>
inline constexpr bool is_made_of_types = false;
template <template <typename...> class X, typename... A>
inline constexpr bool is_made_of_types<X<A...>> = true;
template <typename D>
inline constexpr bool is_made_of_a_type_and_values = false;
template <template <typename, auto...> class X, typename A, auto... V>
inline constexpr bool is_made_of_a_type_and_values<X<A, V...>> = true;
template <typename D>
inline constexpr bool is_made_of_two_types_and_values = false;
template <template <typename, typename, auto...> class X, typename A, typename B, auto... V>
inline constexpr bool is_made_of_two_types_and_values<X<A, B, V...>> = true;
template <typename D>
inline constexpr bool is_made_of_a_value_and_types = false;
template <template <auto, typename...> class X, auto V, typename... A>
inline constexpr bool is_made_of_a_value_and_types<X<V, A...>> = true;
template <typename D>
inline constexpr bool is_made_of_a_type_and_a_template = false;
template <template <typename, template <typename...> class> class X, typename A, template <typename...> class P>
inline constexpr bool is_made_of_a_type_and_a_template<X<A, P>> = true;
template <typename D>
inline constexpr bool is_made_of_values = false;
template <template <auto...> class X, auto... V>
inline constexpr bool is_made_of_values<X<V...>> = true;
template <typename D>
inline constexpr bool is_a_specialization = is_made_of_types<D> || is_made_of_a_type_and_values<D> || is_made_of_two_types_and_values<D>
                                            || is_made_of_a_value_and_types<D> || is_made_of_a_type_and_a_template<D> || is_made_of_values<D>;

/// Whether a template made the class @p D, or the scope it is declared in. sizeof(D) would make such a class, and one the
/// program never meant to complete -- a tag, a std::optional of a class declared only -- does not compile when it is made.
/// Its shape is read first: Clang writes the name its library prefers, `std::string`, for a specialization that has one.
/// Then, for a class nested in a specialization and for what no pattern reads, its name, which holds a '<', in the
/// compiler's spelling of this function: "... [D = the name]", or "made_by_a_template<the name>(...)" from cl and from g++
/// under -fno-pretty-templates.
template <typename D>
consteval bool
made_by_a_template() noexcept {
#if defined(_MSC_VER) && !defined(__clang__)
    constexpr std::string_view spelling = __FUNCSIG__;
#else
    constexpr std::string_view spelling = __PRETTY_FUNCTION__;
#endif
    constexpr std::string_view beside = "D = ", within = "made_by_a_template<";
    constexpr auto             name =
        spelling.find(beside) != spelling.npos ? spelling.find(beside) + beside.size() : spelling.find(within) + within.size();
    static_assert(spelling.find(beside) != spelling.npos || spelling.find(within) != spelling.npos,
                  "qb::detail::made_by_a_template cannot read the name of a class in this compiler's spelling of a function");
    return is_a_specialization<std::remove_cv_t<D>> || spelling.find('<', name) != spelling.npos;
}

/// Whether @p D, an argument of the class template that made @p T, is a class derived from T: asked of a class that is
/// complete already, never of one a template would have to make.
template <typename T, typename D>
consteval bool
argument_derives_from() noexcept {
    if constexpr (!std::is_class_v<D>) {
        return false;
    } else if constexpr (made_by_a_template<D>()) {
        return false;
    } else if constexpr (requires { sizeof(D); }) {
        return std::is_base_of_v<T, D>;
    } else {
        return false;
    }
}
template <typename T, typename D>
inline constexpr bool is_base_of_its_argument = argument_derives_from<T, D>();

/// (c) A CRTP base: X<..., D, ...> with D derived from it, whose copy is the base alone. It is read by the patterns of
/// `is_a_specialization` that hold a type; each is asked with the class given twice, as T and to be read by the pattern.
template <typename T, typename Pattern>
inline constexpr bool is_crtp_base_of_types = false;
template <typename T, template <typename...> class X, typename... A>
inline constexpr bool is_crtp_base_of_types<T, X<A...>> = (is_base_of_its_argument<T, A> || ...);
template <typename T, typename Pattern>
inline constexpr bool is_crtp_base_then_values = false;
template <typename T, template <typename, auto...> class X, typename D, auto... V>
inline constexpr bool is_crtp_base_then_values<T, X<D, V...>> = is_base_of_its_argument<T, D>;
template <typename T, typename Pattern>
inline constexpr bool is_crtp_base_of_two_then_values = false;
template <typename T, template <typename, typename, auto...> class X, typename D, typename E, auto... V>
inline constexpr bool is_crtp_base_of_two_then_values<T, X<D, E, V...>> = is_base_of_its_argument<T, D> || is_base_of_its_argument<T, E>;
template <typename T, typename Pattern>
inline constexpr bool is_crtp_base_after_a_value = false;
template <typename T, template <auto, typename...> class X, auto V, typename... A>
inline constexpr bool is_crtp_base_after_a_value<T, X<V, A...>> = (is_base_of_its_argument<T, A> || ...);
template <typename T, typename Pattern>
inline constexpr bool is_crtp_base_then_a_template = false;
template <typename T, template <typename, template <typename...> class> class X, typename D, template <typename...> class P>
inline constexpr bool is_crtp_base_then_a_template<T, X<D, P>> = is_base_of_its_argument<T, D>;
template <typename T>
inline constexpr bool is_crtp_base = is_crtp_base_of_types<T, T> || is_crtp_base_then_values<T, T> || is_crtp_base_of_two_then_values<T, T>
                                     || is_crtp_base_after_a_value<T, T> || is_crtp_base_then_a_template<T, T>;

/// (d) A class that shares itself: its copy has no owner to share.
template <typename T>
inline constexpr bool shares_itself = requires(T const &callable) { callable.weak_from_this(); };

template <typename Signature>
void takes_std_function(std::function<Signature> const &);

/// (e) The door sees that a call leaves the callable as it was: it takes the door's arguments as const, or holds nothing a
/// call could change. Not a std::function, whose const call operator calls what it holds as non-const.
template <typename T, typename... Args>
inline constexpr bool unchanged_by_its_call =
    std::is_empty_v<T> || (std::is_invocable_v<T const &, Args...> && !requires(T const &callable) { detail::takes_std_function(callable); });

/// Why a name is refused, the first that holds: (b), (c), (d), then (a), (e). std::move(name) is a remedy for the last two
/// alone, so a base that does not copy, or that its call changes, is refused as a base.
enum class callable_refusal { none, of_a_polymorphic_class, is_a_crtp_base, shares_itself, does_not_copy, changed_by_its_call };

template <typename F, typename... Args>
consteval callable_refusal
first_callable_refusal() noexcept {
    using T = std::remove_cvref_t<F>;
    if constexpr (!named_callable<F>)
        return callable_refusal::none;
    else if constexpr (!names_its_own_class<T>)
        return callable_refusal::of_a_polymorphic_class;
    else if constexpr (is_crtp_base<T>)
        return callable_refusal::is_a_crtp_base;
    else if constexpr (shares_itself<T>)
        return callable_refusal::shares_itself;
    else if constexpr (!copies_its_name<F>)
        return callable_refusal::does_not_copy;
    else if constexpr (!unchanged_by_its_call<T, Args...>)
        return callable_refusal::changed_by_its_call;
    else
        return callable_refusal::none;
}
template <typename F, typename... Args>
inline constexpr callable_refusal refusal_of_callable = first_callable_refusal<F, Args...>();

/**
 * @brief Whether a door that calls with @p Args may own the callable deduced as @p F. A temporary, a moved object, a
 *        function, a pointer, a std::reference_wrapper: always. A name: only where its copy is the same callable.
 */
template <typename F, typename... Args>
concept ownable_callable = refusal_of_callable<F, Args...> == callable_refusal::none;

/// The refusal, one message a clause: a holder of an owned callable asks for `value`. std::move(name) is proposed only
/// where it hands the whole callable over.
template <typename F, typename... Args>
struct owns_callable : std::true_type {
    static constexpr callable_refusal refusal = refusal_of_callable<F, Args...>;
    static_assert(refusal != callable_refusal::of_a_polymorphic_class,
                  "a callable given by name is copied, and this name, of a polymorphic class that is not final, may be a part of the object "
                  "behind it (std::move would take that part alone too): give std::ref(name) and keep the object alive until its last call");
    static_assert(refusal != callable_refusal::is_a_crtp_base,
                  "a callable given by name is copied, and this name, of a CRTP base, is a part of the object derived from it "
                  "(std::move would take that part alone too): give std::ref(name) and keep the object alive until its last call");
    static_assert(refusal != callable_refusal::shares_itself,
                  "a callable given by name is copied, and a copy of this one, which shares itself, has no owner to share (nor has what "
                  "std::move makes): give std::ref(name) and keep the object alive until its last call");
    static_assert(refusal != callable_refusal::does_not_copy,
                  "a callable given by name is copied, and this one does not copy: give std::move(name) to hand it over, or "
                  "std::ref(name) and keep the object alive until its last call");
    static_assert(refusal != callable_refusal::changed_by_its_call,
                  "a callable given by name is copied, and a call may change this one, the copy and not your object: give "
                  "std::ref(name) to keep its state in your object, alive until its last call, or std::move(name) to hand it over");
};

/**
 * @brief What a door builds its own callable from: @p func as it was given, a name as a const one where its class copies
 *        from a const one -- its copy constructor is taken, not a constructor template that takes a non-const name.
 */
template <typename F>
[[nodiscard]] constexpr decltype(auto)
to_own(std::remove_reference_t<F> &func) noexcept {
    if constexpr (named_callable<F> && copies_from_const<std::remove_cvref_t<F>>)
        return std::as_const(func);
    else
        return static_cast<F &&>(func);
}

/// The copy of a callable given as const, called as const, that moves: a `T const` does not, and each holder it is handed
/// to would copy it again.
template <typename T>
class called_as_const {
    T callable_;

public:
    explicit constexpr called_as_const(T const &callable)
        : callable_(callable) {}

    template <typename... Args>
    requires requires(T const &callable, Args &&...args) { callable(static_cast<Args &&>(args)...); }
    constexpr decltype(auto)
    operator()(Args &&...args) const noexcept(noexcept(callable_(static_cast<Args &&>(args)...))) {
        return callable_(static_cast<Args &&>(args)...);
    }
};

/// What a door that hands its callable on keeps, and hands on: `owned_callable_t<F>`, but for one given as const.
template <typename F>
using handed_callable_t =
    std::conditional_t<std::is_const_v<owned_callable_t<F>>, called_as_const<std::remove_const_t<owned_callable_t<F>>>, owned_callable_t<F>>;

} // namespace qb::detail

#endif // QB_UTILITY_OWNED_CALLABLE_H
