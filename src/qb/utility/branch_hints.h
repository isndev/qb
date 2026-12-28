/**
 * @file qb/utility/branch_hints.h
 * @brief Branch prediction hint utilities for performance optimization.
 *
 * This file provides utility functions (`qb::likely`, `qb::unlikely`) that give branch prediction hints
 * to the compiler. These functions can potentially improve performance by helping
 * the compiler make better decisions about code generation for conditional
 * branches, especially in performance-critical sections.
 *
 * C++20 note: The standard [[likely]]/[[unlikely]] attributes apply to
 * statements/labels, not to expressions. These helper functions remain the
 * idiomatic way to annotate boolean conditions inline.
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

#ifndef QB_UTILS_BRANCH_HINTS_H
#define QB_UTILS_BRANCH_HINTS_H

namespace qb {

/**
 * @brief Hint for branch prediction when a condition is expected to be true.
 * @ingroup MiscUtils
 * @param expr Boolean expression to evaluate.
 * @return The result of evaluating `expr`.
 */
[[nodiscard]] constexpr bool
likely(bool expr) noexcept {
#ifdef __GNUC__
    return __builtin_expect(expr, true);
#else
    return expr;
#endif
}

/**
 * @brief Hint for branch prediction when a condition is expected to be false.
 * @ingroup MiscUtils
 * @param expr Boolean expression to evaluate.
 * @return The result of evaluating `expr`.
 */
[[nodiscard]] constexpr bool
unlikely(bool expr) noexcept {
#ifdef __GNUC__
    return __builtin_expect(expr, false);
#else
    return expr;
#endif
}

} /* namespace qb */

/**
 * @def QB_ASSUME(cond)
 * @brief Optimiser-only assumption that `cond` holds at this program point.
 *
 * Uses the standard C++23 `[[assume]]` attribute in C++23 mode when available, falling back to
 * vendor-specific built-ins (`__builtin_assume` on Clang, `__assume` on MSVC,
 * `__builtin_unreachable()` gated on `!(cond)` on GCC < 13) to remain portable across compilers
 * that have not yet shipped the attribute.
 *
 * Unlike an `assert`, the expression MUST NOT have side effects: it is not
 * evaluated at runtime. Use `QB_ASSUME` on hot paths to help the optimiser
 * eliminate dead branches (e.g. default-case unreachable after a router
 * lookup, range invariants).
 */
#if defined(__has_cpp_attribute) && ((defined(__cplusplus) && __cplusplus >= 202302L) || (defined(_MSVC_LANG) && _MSVC_LANG >= 202302L))
#if __has_cpp_attribute(assume) >= 202207L
#define QB_ASSUME(cond) [[assume(cond)]]
#endif
#endif
#ifndef QB_ASSUME
#if defined(__clang__)
#define QB_ASSUME(cond) __builtin_assume(cond)
#elif defined(_MSC_VER)
#define QB_ASSUME(cond) __assume(cond)
#elif defined(__GNUC__)
#define QB_ASSUME(cond)              \
    do {                             \
        if (!(cond))                 \
            __builtin_unreachable(); \
    } while (0)
#else
#define QB_ASSUME(cond) static_cast<void>(0)
#endif
#endif

/**
 * @def QB_NOINLINE
 * @brief Keep a function out of line — for the SLOW half of a hot path.
 *
 * A fast path that inlines its own slow half inherits the slow half's register pressure: the
 * caller saves and restores every callee-saved register the cold code needs, on every call,
 * whether or not the cold code runs. `segmented_pipe::allocate_back` measured that shape on
 * the enqueue path (six pushes and six pops around a fast path of a dozen instructions —
 * qb-vs-others, QB-182). Marking the slow half `QB_NOINLINE QB_COLD` leaves the fast half a
 * leaf that touches no callee-saved register.
 */
/**
 * @def QB_COLD
 * @brief Tell the optimiser a function is rarely executed: it is laid out away from the hot
 *        text and its call sites are treated as unlikely. No effect on MSVC.
 */
/**
 * @def QB_MSVC_FORCEINLINE
 * @brief Inline everywhere, and FORCE it on MSVC — for a small hot function that carries a cold branch.
 *
 * MSVC does not shrink-wrap: a call anywhere in a function, however cold its branch, puts the stack frame
 * (save, `sub rsp`, restore) on every path through it; and its inliner gives up on a function the cold branch
 * made bigger. Measured on the suspension-tracking hook (QB-71): the task promise destructors, inlined at their
 * destroy sites before, were called out of line again (6 -> 14 call sites in one TU) -- forced, they are inlined
 * where they were, and the cold branch costs its load and its branch in a function that has a frame already.
 * Not for an `await_suspend` a coroutine calls: MSVC refuses it there (C4714) and keeps the call. The other
 * compilers shrink-wrap and inline these on their own: plain `inline`.
 */
/**
 * @def QB_MSVC_NOINLINE
 * @brief Out of line on MSVC, plain `inline` elsewhere — for a rare read behind `[[unlikely]]` on a hot path.
 *
 * MSVC leaves a block of one or two instructions where the source has it, whatever the attribute says, and the hot
 * path jumps over it: one more taken branch each time. A call it lays out after the hot code (the width of a wide
 * event, `detail::event_wire::buckets`, Huly QB-1455). What lives across that call takes a callee-saved register the
 * function then saves at every call of its own: none more in the loop that receives the events, one in a reply, whose
 * rare case is a whole function instead (`copy_wide_event`). GCC and Clang move the block on the attribute alone and
 * need no call: plain `inline`.
 */
#if defined(_MSC_VER) && !defined(__clang__)
#define QB_NOINLINE __declspec(noinline)
#define QB_COLD
#define QB_MSVC_FORCEINLINE __forceinline
#define QB_MSVC_NOINLINE __declspec(noinline)
#else
#define QB_NOINLINE __attribute__((noinline))
#define QB_COLD __attribute__((cold))
#define QB_MSVC_FORCEINLINE inline
#define QB_MSVC_NOINLINE inline
#endif

/**
 * @brief Inline everywhere, and FORCE it on GCC and Clang -- for a small hot member a large unit's budget would drop.
 *
 * GCC spends one `inline-unit-growth` budget per translation unit: a unit that also instantiates big templates
 * (a channel's timed awaiters beside its plain `send` / `recv`, Huly QB-1225) runs out of it, and the four small
 * members every message passes through -- `await_ready` / `await_resume` of the plain awaiters -- come out of
 * line for every coroutine of the unit: +23 instructions a message (+11 %) on g++ 14 x86-64, while
 * the same code in a smaller unit is inlined. `[[gnu::always_inline]]` takes those members out of the budget.
 * MSVC inlines them on its own and refuses `__forceinline` into a coroutine (C4714): plain `inline` there.
 */
#if defined(__GNUC__) || defined(__clang__)
#define QB_GNU_ALWAYS_INLINE [[gnu::always_inline]] inline
#else
#define QB_GNU_ALWAYS_INLINE inline
#endif

/**
 * @brief Inline everywhere, and FORCE it on every compiler -- for a small hot member that plain functions alone call.
 *
 * `QB_GNU_ALWAYS_INLINE` forces nothing under MSVC, which refuses `__forceinline` into a coroutine (C4714). Where no
 * coroutine is the caller cl may keep such a member a call all the same: the two halves of a registry's broadcast
 * (`session_registry::snapshot_into_()`, `~broadcast_pass()`) were two calls with cl 19.51, 11 instructions of each
 * broadcast (x64, /O2; Huly QB-1396). A coroutine that broadcasts calls `stream()`, which is not forced: nothing is
 * refused there. `QB_GNU_ALWAYS_INLINE` on GCC and Clang, `__forceinline` on MSVC.
 */
#if defined(_MSC_VER) && !defined(__clang__)
#define QB_ALWAYS_INLINE __forceinline
#else
#define QB_ALWAYS_INLINE QB_GNU_ALWAYS_INLINE
#endif

/**
 * @def QB_NO_SANITIZE_VPTR
 * @brief On the constructor of a CRTP base that names its derived object and hands the reference on: clang's two checks
 *        of a cast to a derived class, `-fsanitize=vptr` and `-fsanitize=cfi-derived-cast`, leave that function out.
 *
 * `tcp::client<_Derived, ...>`'s constructor attaches the protocol `_Derived` declares --
 * `switch_protocol<typename _Derived::Protocol>(static_cast<_Derived &>(*this))` -- while the base is constructed, before
 * the derived constructor's body, where `protocol()` is usable for that reason. The cast names the enclosing object
 * (C++20 [expr.static.cast]/2: the result refers to the enclosing `D` when the `B` is a base class subobject of a `D`);
 * for an object under construction [basic.life]/6-7 defer to [class.cdtor], whose paragraph 3 restricts the conversion
 * TO a base class and says nothing of this one. Nothing is done with the reference there but keeping it: the protocol's
 * constructor stores it (`AProtocol::_io`), a listener's registration stores it (`base<>`), and no member of the derived
 * object is read or called before its own constructor runs.
 *
 * clang's vptr check reads the object's vptr at such a cast, and while the base is constructed that vptr names a base
 * constructed before it (`qb::Actor`, for an actor that is a client), or nothing yet. A program of the canonical shape
 * -- `class C : public qb::Actor, public qb::io::use<C>::tcp::client<> { using Protocol = ...; };` -- was reported in
 * qb's header for it by every clang whose `-fsanitize=undefined` includes `vptr`: through clang 20; clang 21 took it
 * out of the group, where `-fsanitize=undefined,vptr` asks for it again. `cfi-derived-cast`, which a program built with
 * `-fsanitize=cfi` has, asks the same question of the same cast, and stops the program there: it traps by default. The
 * attribute takes the two checks out of THAT function alone: every other check still runs in it, and every other
 * function keeps the two -- a member function of the base that names its derived object once constructed is checked as
 * before.
 *
 * Only for a constructor or a destructor (or a function they alone call) of a base whose derived object is, there,
 * not yet or no longer what its vptr says, and that does nothing with the reference but hand it on. Clang only, and
 * nothing on any other compiler: g++ puts no vptr check on a reference downcast (g++ 14 reports neither this one nor a
 * wrong one of a complete object), MSVC has no such check, and clang-cl refuses `-fsanitize=vptr` for its target; every
 * clang qb supports, clang-cl among them, knows the two names.
 */
#if defined(__clang__)
#define QB_NO_SANITIZE_VPTR __attribute__((no_sanitize("vptr", "cfi-derived-cast")))
#else
#define QB_NO_SANITIZE_VPTR
#endif

#endif /* QB_UTILS_BRANCH_HINTS_H */
