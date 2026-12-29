/**
 * @file qb/io/async/coroutine/scope.h
 * @brief Coroutine scope for lifetime management
 *
 * Provides structured concurrency for coroutines with automatic cleanup.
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
 * @ingroup Coroutine
 */

#ifndef QB_IO_ASYNC_COROUTINE_SCOPE_H
#define QB_IO_ASYNC_COROUTINE_SCOPE_H

#include "task.h"
#include "utils.h"
#include "cancellation.h"
#include "sync.h"           // semaphore — coroutine_scope's concurrency limiter is one
#include <qb/system/time.h> // qb::duration
#include <algorithm>
#include <vector>
#include <memory>
// NOTE: No <mutex> / <atomic> needed here — coroutine_scope and all its
// helpers run exclusively on one qb-io thread under the cooperative scheduler.
// Only one coroutine can be active at a time, so plain bools and plain
// vectors are sufficient.
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>

#if defined(QB_DEBUG_SCOPE) && QB_DEBUG_SCOPE
#include <cstdio>
// Standard C++20 __VA_OPT__ elides the comma when no trailing args are passed
// (MSVC needs the conformant preprocessor /Zc:preprocessor, enabled by qb's build).
#define QB_SCOPE_TRACE(fmt, ...) std::fprintf(stderr, "[scope] " fmt "\n" __VA_OPT__(, ) __VA_ARGS__)
#else
#define QB_SCOPE_TRACE(fmt, ...) ((void) 0)
#endif

namespace qb::io::async {

/**
 * @brief Manages a collection of coroutines with structured concurrency
 *
 * A coroutine_scope keeps track of the coroutines it spawns: `co_await join_all()` waits for them to
 * complete. Its destructor cannot wait: it applies the scope's cleanup_policy, and returns.
 *
 * Single-thread: all methods and spawned tasks run on the same thread
 * as the scheduler; do not share a scope across threads.
 *
 * Usage:
 * @code
 * task<void> parent() {
 *     coroutine_scope scope;
 *
 *     scope.spawn(worker1());
 *     scope.spawn(worker2());
 *     scope.spawn(worker3());
 *
 *     // Wait for all
 *     co_await scope.join_all();
 * }
 * @endcode
 */
class coroutine_scope {
public:
    /**
     * @brief Policy for scope cleanup
     */
    enum class cleanup_policy {
        join_all,   // The program awaits join_all() itself: destruction does not wait, a Debug build warns
        cancel_all, // Cancel all on destruction (default)
        detach      // Let coroutines run independently
    };

private:
    struct task_state {
        bool               completed{false};
        size_t             completion{0}; ///< its rank among the scope's completions, from 1; join_any answers the lowest
        std::exception_ptr error;
    };

    /**
     * @brief Stable heap state shared between the scope and spawned coroutines.
     *
     * join_all_waiter_slots / join_any_waiter_slots hold shared_ptr to handle
     * slots. An awaiter's await_resume() nulls its slot (*slot = {}) before the
     * coroutine frame is allowed to be destroyed. on_task_done() reads *slot and
     * skips null/done entries — no dangling-handle dereference possible.
     */
    struct scope_impl {
        using handle_slot = std::shared_ptr<std::coroutine_handle<>>;

        std::vector<std::shared_ptr<task_state>> tasks;
        size_t                                   active_count{0};
        size_t                                   completions{0};        ///< tasks completed so far: the next one's rank is completions + 1
        std::vector<handle_slot>                 join_all_waiter_slots; ///< one per concurrent join_all
        std::vector<handle_slot>                 join_any_waiter_slots; ///< one per concurrent join_any
        std::exception_ptr                       first_error;
        // Shares state with the owning scope's _cancel_token (set in the scope ctor;
        // null_token until then so an un-wired impl allocates nothing). run_wrapped
        // consults it to tell a cooperative stop (cancel_all() asked the worker to
        // unwind) apart from a genuine task failure.
        cancellation_token cancel_token{null_token};

        static void
        wake_slots(std::vector<handle_slot> &slots) {
            for (auto &slot : slots) {
                if (!slot)
                    continue;
                auto h = *slot;
                if (h && !h.done())
                    schedule_via_current(h);
            }
            slots.clear();
        }

        /// Whether a worker's cancelled_error is its failure.
        ///
        /// A worker that unwinds via cancelled_error BECAUSE this scope was
        /// cancelled is honouring a cooperative stop the caller themselves
        /// requested (cancel_all() / the cancel_all dtor policy) — it is not a
        /// task failure. Recording it as first_error would make the matching
        /// join_all() rethrow the very cancellation the caller triggered,
        /// forcing every cancel_all()+join_all() site to wrap join_all in a
        /// try/catch just to swallow its own signal (and silently skip any
        /// post-join work, which reads from the outside as a hung join_all).
        /// The scope then drains cleanly. A cancelled_error from
        /// an UNRELATED token (scope not cancelled) is still surfaced — e.g.
        /// parallel(), whose scope is never cancelled, must propagate it
        /// rather than hand back empty result optionals.
        [[nodiscard]] bool
        cancellation_is_failure() const noexcept {
            return !cancel_token.is_cancelled();
        }

        void
        on_task_done(task_state &task, std::exception_ptr const &err) {
            QB_SCOPE_TRACE("on_task_done enter active_before=%zu err=%d", active_count, (int) (!!err));
            task.completed  = true;
            task.completion = ++completions;
            task.error      = err;
            if (err && !first_error)
                first_error = err;
            --active_count;
            QB_SCOPE_TRACE("on_task_done active_after=%zu any_slots=%zu all_slots=%zu", active_count, join_any_waiter_slots.size(),
                           join_all_waiter_slots.size());
            // join_any: wake all waiters; they re-check which task completed
            if (!join_any_waiter_slots.empty()) {
                QB_SCOPE_TRACE("on_task_done waking %zu join_any slots", join_any_waiter_slots.size());
                wake_slots(join_any_waiter_slots);
            }
            // join_all: wake only when the very last task finishes
            if (active_count == 0 && !join_all_waiter_slots.empty()) {
                QB_SCOPE_TRACE("on_task_done waking %zu join_all slots", join_all_waiter_slots.size());
                wake_slots(join_all_waiter_slots);
            }
        }
    };

    std::shared_ptr<scope_impl> _impl;
    cancellation_token          _cancel_token;
    cleanup_policy              _policy;

public:
    explicit coroutine_scope(cleanup_policy policy = cleanup_policy::cancel_all)
        : _impl(std::make_shared<scope_impl>())
        , _policy(policy) {
        // Share the scope's cancellation state into the impl so run_wrapped can
        // recognise a worker that unwound because of THIS scope's cancel_all().
        _impl->cancel_token = _cancel_token;
    }

    /**
     * @brief Destructor - applies cleanup policy
     *
     * Per policy:
     *   - `join_all` is *best-effort*: if the caller forgot to `co_await
     *     join_all()` before the scope goes out of scope, spawned tasks
     *     keep running via `scope_impl` (they hold a shared_ptr to it).
     *     We now emit a debug-only warning so the misuse is discoverable.
     *   - `detach` clears our list; tasks keep running because
     *     `scope_impl` is shared.
     *   - `cancel_all` signals the scope's token; coroutines that honour
     *     cancellation terminate cooperatively.
     */
    ~coroutine_scope() {
        QB_SCOPE_TRACE("dtor policy=%d tasks=%zu", (int) _policy, _impl ? _impl->tasks.size() : 0u);
        if (!_impl)
            return;
        switch (_policy) {
            case cleanup_policy::join_all:
#ifndef NDEBUG // abi-lint: allow 88fe176df581 a warning printed to stderr: nothing returned, stored or defined
                if (_impl->active_count != 0) {
                    std::fprintf(stderr,
                                 "[scope][warn] ~coroutine_scope(join_all) destroyed with "
                                 "%zu active tasks — you should `co_await join_all()` before "
                                 "the scope goes out of scope.\n",
                                 _impl->active_count);
                }
#endif
                break;

            case cleanup_policy::cancel_all:
                cancel_all();
                break;

            case cleanup_policy::detach:
                _impl->tasks.clear();
                break;
        }
    }

    // Non-copyable, movable (_impl is a shared_ptr so move is always safe)
    coroutine_scope(const coroutine_scope &)            = delete;
    coroutine_scope &operator=(const coroutine_scope &) = delete;

    coroutine_scope(coroutine_scope &&other) noexcept
        : _impl(std::move(other._impl))
        , _cancel_token(std::move(other._cancel_token))
        , _policy(other._policy) {}

    coroutine_scope &
    operator=(coroutine_scope &&other) noexcept {
        if (this != &other) {
            _impl         = std::move(other._impl);
            _cancel_token = std::move(other._cancel_token);
            _policy       = other._policy;
        }
        return *this;
    }

    /**
     * @brief Spawn a task in this scope.
     *
     * Ownership note: the inner task's coroutine frame is managed by
     * run_wrapped, which holds a shared_ptr to the scope's impl.
     */
    template <typename T>
    void
    spawn(task<T> t) {
        auto       state = std::make_shared<task_state>();
        task<void> owner = run_wrapped(_impl, state, std::move(t));
        admission  one{*_impl, std::move(state)};
        coro_scheduler().spawn(std::move(owner));
        one.keep();
    }

    /**
     * @brief Spawn a callable (lambda/functor) safely — closure is owned.
     *
     * Identical motivation as CoroutineScheduler::spawn(Callable): the
     * callable is moved into an owning wrapper coroutine frame so its
     * captures remain valid for the full coroutine lifetime. It is called
     * before this returns, as there: refused its memory, this throws
     * `std::bad_alloc` and the scope is as it was; any other exception is
     * the task's, for `join_all()`.
     *
     * Usage:
     * @code
     * // BROKEN — lambda can dangle at end of loop iteration:
     * scope.spawn([data, i]() -> task<void> { co_await process(data, i); }());
     *
     * // SAFE — pass the lambda without ():
     * scope.spawn([data, i]() -> task<void> { co_await process(data, i); });
     * @endcode
     */
    template <typename Callable>
    requires std::invocable<Callable> && (!std::same_as<std::decay_t<Callable>, task<void>>)
    void
    spawn(Callable fn) {
        auto       state = std::make_shared<task_state>();
        task<void> owner = run_called(_impl, state, std::move(fn)); // keeps the scope's state past `one`, whatever `fn` does
        admission  one{*_impl, std::move(state)};
        detail::spawn_called(coro_scheduler(), {}, std::move(owner));
        one.keep();
    }

private:
    /// One more task of the scope, counted from here; gone again at the end of the block, unless it was spawned.
    class admission {
        scope_impl       *_impl;
        task_state const *_state;

    public:
        admission(scope_impl &impl, std::shared_ptr<task_state> &&state)
            : _impl(&impl)
            , _state(state.get()) {
            impl.tasks.push_back(std::move(state));
            ++impl.active_count;
            QB_SCOPE_TRACE("spawn impl=%p active=%zu", (void *) _impl, _impl->active_count);
        }
        admission(admission const &)            = delete;
        admission &operator=(admission const &) = delete;
        ~admission() {
            if (_impl) [[unlikely]] {
                --_impl->active_count;
                // Not always the last one: a callable may spawn here before it is refused its memory.
                std::erase_if(_impl->tasks, [this](auto const &state) { return state.get() == _state; });
                // It may have run the loop too: with no task left, no end of one will wake what waits for it.
                if (_impl->active_count == 0) {
                    scope_impl::wake_slots(_impl->join_any_waiter_slots);
                    scope_impl::wake_slots(_impl->join_all_waiter_slots);
                }
            }
        }
        void
        keep() noexcept {
            _impl = nullptr;
        }
    };

    template <typename T>
    static task<void>
    run_wrapped(std::shared_ptr<scope_impl> impl, std::shared_ptr<task_state> state, task<T> inner) {
        std::exception_ptr err;
        try {
            co_await std::move(inner); // the frame's own task: awaited in place, no borrow (Huly QB-1243)
        } catch (const cancelled_error &) {
            if (impl->cancellation_is_failure())
                err = std::current_exception();
        } catch (...) {
            err = std::current_exception();
        }
        impl->on_task_done(*state, err);
    }

    /// The same for a callable, a VALUE PARAMETER: this frame keeps it, whatever becomes of the caller's.
    template <typename F>
    static task<void>
    run_called(std::shared_ptr<scope_impl> impl, std::shared_ptr<task_state> state, F fn) {
        std::exception_ptr err;
        detail::called     made{fn};
        try {
            co_await made;
            if constexpr (!decltype(made)::is_task)
                co_await made.answer();
        } catch (const cancelled_error &) {
            if (impl->cancellation_is_failure())
                err = std::current_exception();
        } catch (...) {
            err = std::current_exception();
        }
        impl->on_task_done(*state, err);
    }

public:
    /**
     * @brief Spawn a cancellable task
     * @tparam T Task return type
     * @param t Task to spawn
     * @param token Cancellation token (uses scope's token if not provided)
     */
    template <typename T>
    void
    spawn_cancellable(task<T> &&t, std::optional<cancellation_token> token = std::nullopt) {
        cancellation_token use_token = token.value_or(_cancel_token);
        // Use a static function (not a lambda) to avoid the dangling-lambda-pointer
        // bug: if a local lambda were used here, the compiler might store a pointer
        // to it in the spawned coroutine frame; the lambda would dangle after
        // spawn_cancellable returns.
        spawn(cancellable_wrapper<T>(std::move(t), std::move(use_token)));
    }

private:
    // Static free function: inner and token are VALUE parameters in the coroutine
    // frame, so their lifetime is independent of the call site.
    template <typename T>
    static task<T>
    cancellable_wrapper(task<T> inner, cancellation_token token) {
        co_return co_await make_cancellable(std::move(inner), std::move(token), true);
    }

public:
    /**
     * @brief Cancel all tasks in this scope
     */
    void
    cancel_all() {
        _cancel_token.cancel();
    }

    /**
     * @brief Get the scope's cancellation token
     */
    cancellation_token
    cancel_token() const {
        return _cancel_token;
    }

    /**
     * @brief Wait for all tasks to complete (event-driven, zero polling)
     *
     * Suspends the caller directly; the last completing task wakes it.
     * Rethrows the first error encountered, if any. A worker that unwound via
     * `cancelled_error` because of THIS scope's own `cancel_all()` (or its
     * `cancel_all` destructor policy) is a cooperative stop, not an error: it is
     * absorbed here so `cancel_all()` + `join_all()` drains cleanly without the
     * caller having to wrap `join_all()` in a try/catch to swallow the very
     * cancellation it requested (see run_wrapped()). A `cancelled_error` from an
     * unrelated token is still rethrown.
     */
    task<void>
    join_all() {
        QB_SCOPE_TRACE("join_all start active=%zu", _impl->active_count);

        // Slot is shared with scope_impl. await_resume() nulls *slot so
        // on_task_done() can never use a dangling handle.
        auto slot = std::make_shared<std::coroutine_handle<>>();

        struct join_all_awaiter {
            std::shared_ptr<scope_impl>              impl;
            std::shared_ptr<std::coroutine_handle<>> slot;

            // The deleted copy below → non-aggregate; provide the ctor the brace-init relies on.
            join_all_awaiter(std::shared_ptr<scope_impl> i, std::shared_ptr<std::coroutine_handle<>> s)
                : impl(std::move(i))
                , slot(std::move(s)) {}

            // Destroyed while still parked (e.g. a when_any/race loser reclaim): await_resume() never
            // ran, so *slot still holds our (about-to-be-freed) handle and on_task_done()/wake_slots
            // would dereference it (h.done()). Null it so the wake path skips us. impl also holds the
            // slot, so the null is observed there too.
            // Neither copyable nor movable (Huly QB-1000): its destructor clears the shared slot the live join is
            // parked in, so a copy destroyed first emptied it and the join never resumed.
            join_all_awaiter(const join_all_awaiter &)            = delete;
            join_all_awaiter(join_all_awaiter &&)                 = delete;
            join_all_awaiter &operator=(const join_all_awaiter &) = delete;
            join_all_awaiter &operator=(join_all_awaiter &&)      = delete;

            ~join_all_awaiter() {
                if (slot)
                    *slot = {};
            }

            [[nodiscard]] bool
            await_ready() const noexcept {
                return impl->active_count == 0;
            }

            bool
            await_suspend(std::coroutine_handle<> h) {
                ::qb::io::async::detail::track_suspension(h.address(), "scope join");
                if (impl->active_count == 0) {
                    schedule_via_current(h);
                    return true;
                }
                *slot = h;
                impl->join_all_waiter_slots.push_back(slot);
                return true;
            }

            void
            await_resume() noexcept {
                *slot = {};
            }
        };

        // A local awaiter no test can name: the oracle of Huly QB-1000 sits beside its definition.
        static_assert(!std::is_copy_constructible_v<join_all_awaiter> && !std::is_move_constructible_v<join_all_awaiter>);
        static_assert(!std::is_copy_assignable_v<join_all_awaiter> && !std::is_move_assignable_v<join_all_awaiter>);

        co_await join_all_awaiter{_impl, slot};
        QB_SCOPE_TRACE("join_all done");
        if (_impl->first_error)
            std::rethrow_exception(_impl->first_error);
    }

    /**
     * @brief Wait for any task to complete (event-driven)
     * @return Index of the first completed task, or total_count() if empty
     * @details First in completion order, not the lowest completed index: the caller's wake goes
     *          through the ready queue, so a task that finishes before it resumes -- a loaded loop
     *          runs every expired timer in one pass -- is completed too, and is not the answer
     *          (Huly QB-1217). A scope with no task -- never spawned into, or emptied by
     *          `prune_completed()` -- has nothing that could ever wake the caller, so it answers at
     *          once with the sentinel `total_count()` (Huly QB-283). Compare the result with
     *          `total_count()` to tell the two apart; a task spawned AFTER the call is not waited for.
     */
    task<size_t>
    join_any() {
        QB_SCOPE_TRACE("join_any start tasks=%zu", _impl->tasks.size());

        auto slot = std::make_shared<std::coroutine_handle<>>();

        struct join_any_awaiter {
            std::shared_ptr<scope_impl>              impl;
            std::shared_ptr<std::coroutine_handle<>> slot;

            join_any_awaiter(std::shared_ptr<scope_impl> i, std::shared_ptr<std::coroutine_handle<>> s)
                : impl(std::move(i))
                , slot(std::move(s)) {}

            // Destroyed while still parked (when_any/race loser reclaim): null *slot so
            // on_task_done()/wake_slots skip our freed handle instead of dereferencing it.
            // Neither copyable nor movable (Huly QB-1000): see join_all_awaiter.
            join_any_awaiter(const join_any_awaiter &)            = delete;
            join_any_awaiter(join_any_awaiter &&)                 = delete;
            join_any_awaiter &operator=(const join_any_awaiter &) = delete;
            join_any_awaiter &operator=(join_any_awaiter &&)      = delete;

            ~join_any_awaiter() {
                if (slot)
                    *slot = {};
            }

            // Ready when a task has completed -- or when there is no task at all: only a finishing
            // task wakes a parked join_any, so an empty list would park the caller for good.
            [[nodiscard]] bool
            resolved() const noexcept {
                if (impl->tasks.empty())
                    return true;
                for (const auto &t : impl->tasks)
                    if (t->completed)
                        return true;
                return false;
            }

            [[nodiscard]] bool
            await_ready() const noexcept {
                return resolved();
            }

            bool
            await_suspend(std::coroutine_handle<> h) {
                ::qb::io::async::detail::track_suspension(h.address(), "scope join");
                if (resolved()) {
                    schedule_via_current(h);
                    return true;
                }
                *slot = h;
                impl->join_any_waiter_slots.push_back(slot);
                return true;
            }

            size_t
            await_resume() noexcept {
                *slot = {};

                const auto &tasks = impl->tasks;
                size_t      first = tasks.size();
                for (size_t i = 0; i < tasks.size(); ++i)
                    if (tasks[i]->completed && (first == tasks.size() || tasks[i]->completion < tasks[first]->completion))
                        first = i;
                return first;
            }
        };

        // A local awaiter no test can name: the oracle of Huly QB-1000 sits beside its definition.
        static_assert(!std::is_copy_constructible_v<join_any_awaiter> && !std::is_move_constructible_v<join_any_awaiter>);
        static_assert(!std::is_copy_assignable_v<join_any_awaiter> && !std::is_move_assignable_v<join_any_awaiter>);

        co_return co_await join_any_awaiter{_impl, slot};
    }

    /**
     * @brief Wait for all tasks with a wall-clock deadline (event-driven)
     *
     * Safety: the timer coroutine holds a shared_ptr to the handle slot.
     * await_resume() nulls the slot before the join_all_for frame can be
     * destroyed, so the timer never calls schedule_via_current on a dangling
     * handle even if it fires after the awaiting coroutine has moved on.
     *
     * @return true if all completed within timeout, false on timeout
     */
    task<bool>
    join_all_for(qb::duration timeout) {
        if (_impl->active_count == 0)
            co_return true;

        // Single shared slot used by BOTH on_task_done and the timer.
        // await_resume() nulls it — whichever path wins, the other finds null.
        auto slot = std::make_shared<std::coroutine_handle<>>();

        struct timed_join_awaiter {
            std::shared_ptr<scope_impl>              impl;
            std::shared_ptr<std::coroutine_handle<>> slot;
            qb::duration                             timeout_ms;
            // Tracks the spawned join_all_timer frame so it can be reclaimed when the join resolves
            // first (or this branch is reclaimed) instead of lingering parked for the full timeout.
            std::shared_ptr<std::coroutine_handle<>> timer_slot{std::make_shared<std::coroutine_handle<>>()};

            timed_join_awaiter(std::shared_ptr<scope_impl> i, std::shared_ptr<std::coroutine_handle<>> s, qb::duration t)
                : impl(std::move(i))
                , slot(std::move(s))
                , timeout_ms(t) {}

            // Destroyed while still parked (when_any/race loser reclaim) OR resolved normally: null
            // *slot so neither on_task_done() nor the join_all_timer dereferences our freed handle in
            // wake_slots / on expiry, and tear down the timeout timer if it is still parked (it self-
            // clears *timer_slot once fired, so cancel_spawned is a no-op then). Mirrors with_deadline.
            // Neither copyable nor movable (Huly QB-1000): see join_all_awaiter; its destructor also reclaims the
            // timeout's timer.
            timed_join_awaiter(const timed_join_awaiter &)            = delete;
            timed_join_awaiter(timed_join_awaiter &&)                 = delete;
            timed_join_awaiter &operator=(const timed_join_awaiter &) = delete;
            timed_join_awaiter &operator=(timed_join_awaiter &&)      = delete;

            ~timed_join_awaiter() {
                if (slot)
                    *slot = {};
                if (timer_slot && *timer_slot)
                    detail::cleanup_cancel_spawned(std::exchange(*timer_slot, {}));
            }

            [[nodiscard]] bool
            await_ready() const noexcept {
                return impl->active_count == 0;
            }

            bool
            await_suspend(std::coroutine_handle<> h) {
                ::qb::io::async::detail::track_suspension(h.address(), "scope join");
                if (impl->active_count == 0) {
                    schedule_via_current(h);
                    return true;
                }
                *slot = h;
                impl->join_all_waiter_slots.push_back(slot);
                // Timer also holds the slot; reads *slot on expiry. spawn_tracked so the dtor can
                // reclaim it the instant the join resolves first.
                *timer_slot = coro_scheduler().spawn_tracked(join_all_timer(slot, {timer_slot, *timer_slot}, timeout_ms));
                return true;
            }

            bool
            await_resume() noexcept {
                *slot = {}; // invalidate — timer and on_task_done find null
                return impl->active_count == 0;
            }
        };

        // A local awaiter no test can name: the oracle of Huly QB-1000 sits beside its definition.
        static_assert(!std::is_copy_constructible_v<timed_join_awaiter> && !std::is_move_constructible_v<timed_join_awaiter>);
        static_assert(!std::is_copy_assignable_v<timed_join_awaiter> && !std::is_move_assignable_v<timed_join_awaiter>);

        co_return co_await timed_join_awaiter{_impl, slot, timeout};
    }

    // -----------------------------------------------------------------------
    // Inspection helpers (public)
    // -----------------------------------------------------------------------

    /** @brief Number of tasks not yet completed */
    size_t
    active_count() const noexcept {
        return _impl->active_count;
    }

    size_t
    total_count() const noexcept {
        return _impl->tasks.size();
    }

    /** @brief Remove completed entries from the internal list to free memory */
    void
    prune_completed() {
        auto &tasks = _impl->tasks;
        tasks.erase(std::remove_if(tasks.begin(), tasks.end(), [](const auto &s) { return s->completed; }), tasks.end());
    }

    bool
    empty() const noexcept {
        return _impl->active_count == 0;
    }

    /** @brief Rethrow first stored error, if any */
    void
    rethrow_if_error() const {
        if (_impl->first_error)
            std::rethrow_exception(_impl->first_error);
    }

private:
    /**
     * @brief Timer coroutine for join_all_for.
     *
     * Reads the slot after the delay. If await_resume() already nulled it,
     * the join completed normally — no-op. If not, the timeout wins: wake the
     * join_all_for awaiter. Parameters are stored by VALUE in the coroutine frame — no dangling refs; `timer_slot`
     * clears itself when the frame goes, fired or not (Huly QB-1238).
     */
    static task<void>
    join_all_timer(std::shared_ptr<std::coroutine_handle<>> slot, detail::spawned_state<std::coroutine_handle<>> timer_slot,
                   qb::duration delay) {
        co_await sleep(delay);
        QB_SCOPE_TRACE("join_all_timer fired");
        // Fired: this frame self-reclaims at final_suspend. Clear the tracked handle so a later
        // timed_join_awaiter dtor cannot cancel_spawned() a frame that reused this address.
        if (timer_slot)
            *timer_slot = {};
        auto h = *slot;
        if (h && !h.done())
            schedule_via_current(h);
    }
};

/**
 * @brief Scope of the `join_all` policy, which is best-effort: a destructor cannot wait, so `co_await join_all()` before it goes
 *
 * Usage:
 * @code
 * task<void> parent() {
 *     joining_scope scope;
 *     scope.spawn(worker());
 *     co_await scope.join_all();  // without it, worker() goes on after parent() has returned
 * }
 * @endcode
 */
class joining_scope : public coroutine_scope {
public:
    joining_scope()
        : coroutine_scope(cleanup_policy::join_all) {}
};

/**
 * @brief Scope guard that cancels on destruction (default behavior)
 */
class cancelling_scope : public coroutine_scope {
public:
    cancelling_scope()
        : coroutine_scope(cleanup_policy::cancel_all) {}
};

/**
 * @brief Scope that detaches tasks on destruction
 */
class detaching_scope : public coroutine_scope {
public:
    detaching_scope()
        : coroutine_scope(cleanup_policy::detach) {}
};

/**
 * @brief Helper: run a task and store its result in an optional
 * @tparam T Task return type
 * @param t Task to run
 * @param result Where to store the result
 * @ingroup Coroutine
 */
template <typename T>
task<void>
capture_result(task<T> t, std::optional<T> &result) {
    result.emplace(co_await std::move(t)); // emplace: a move-constructible, non-assignable T is valid
}

namespace detail {
// Shared-ownership variant used by parallel(): the worker co-owns its result slot
// (shared_ptr by value in its frame) so a parallel() frame reclaimed while parked at
// join_all() — a when_any / with_deadline loser, or actor-scope cancellation — never
// leaves this detached worker writing through a freed slot (use-after-free). Mirrors
// parallel_map_worker.
// `void` branches store a `std::monostate` (detail::value_slot_t) so `parallel()` accepts
// `task<void>` — the default task type — like any other. See task.h for the trait.
template <typename T>
task<void>
capture_result_shared(task<T> t, std::shared_ptr<std::optional<value_slot_t<T>>> result) {
    if constexpr (std::is_void_v<T>) {
        co_await std::move(t);
        result->emplace();
    } else {
        result->emplace(co_await std::move(t)); // emplace: a non-assignable T is valid
    }
}

template <typename Scope, typename ResultsTuple, typename TasksTuple, size_t... Is>
void
spawn_capture_impl(Scope &scope, ResultsTuple &results, TasksTuple &tasks_tuple, std::index_sequence<Is...>) {
    (scope.spawn(capture_result_shared(std::move(std::get<Is>(tasks_tuple)), std::get<Is>(results))), ...);
}
} // namespace detail

/**
 * @brief Execute multiple tasks concurrently and wait for all
 * @tparam Tasks Task types
 * @param tasks Tasks to execute
 * @return Task that returns tuple of results
 * @ingroup Coroutine
 */
template <typename... Tasks>
task<std::tuple<detail::value_slot_t<typename Tasks::value_type>...>>
parallel(Tasks... tasks) {
    coroutine_scope scope(coroutine_scope::cleanup_policy::join_all);

    // Each result slot is a shared_ptr co-owned by its worker (see spawn_capture_impl):
    // a parallel() frame reclaimed while parked at join_all() (a when_any / with_deadline
    // loser, or actor-scope cancellation) must not leave a detached worker writing through
    // a freed slot (use-after-free). The workers keep the slots alive until they finish.
    auto                 results = std::make_tuple(std::make_shared<std::optional<detail::value_slot_t<typename Tasks::value_type>>>()...);
    std::tuple<Tasks...> tasks_tuple(std::move(tasks)...);

    detail::spawn_capture_impl(scope, results, tasks_tuple, std::index_sequence_for<Tasks...>{});

    co_await scope.join_all();

    co_return std::apply([](auto &&...slots) { return std::tuple(std::move(**slots)...); }, results);
}

/**
 * @brief Run function with scoped task lifetime
 * @tparam F Function type
 * @param f Function taking coroutine_scope&
 * @return Task with function result
 * @ingroup Coroutine
 */
template <typename F>
auto
with_scope(F f) -> task<typename std::invoke_result_t<F, coroutine_scope &>::value_type> {
    coroutine_scope scope;
    co_return co_await f(scope);
}

/**
 * @brief Repeat a task until cancelled or predicate fails
 * @tparam F Task factory
 * @tparam P Predicate type
 * @param factory Function creating new tasks
 * @param should_continue Predicate checking if should continue
 * @param cancel_token Cancellation token (optional; without one, the empty token, which never cancels and allocates nothing)
 * @return Task that loops
 * @ingroup Coroutine
 */
template <typename F, typename P>
task<void>
repeat_while(F factory, P should_continue, cancellation_token cancel_token = cancellation_token{null_token}) {
    while (!cancel_token.is_cancelled() && should_continue()) {
        auto t = factory();
        co_await make_cancellable(std::move(t), cancel_token, false);
    }
}

namespace detail {

// Free function (not a lambda): parameters are stored BY VALUE in the coroutine
// frame by the standard, so there is no dangling-lambda-pointer risk here even
// when this task is spawned from inside a loop.
//
// `sem` and the result vector are co-owned by shared_ptr: parallel_map's coordinator
// frame may be destroyed while parked at join_all() (a when_any / with_deadline loser,
// or actor-scope cancellation) while these detached workers are still in flight. Holding
// both alive for the worker's whole lifetime degrades a reclaimed coordinator to harmless
// wasted work instead of a use-after-free write through freed frame storage.
// `R` is already the storage type (detail::value_slot_t of the mapped task's value_type),
// so a `task<void>` mapper stores a `std::monostate` marker instead of failing to compile.
template <typename F, typename Item, typename R>
task<void>
parallel_map_worker(std::shared_ptr<semaphore> sem, F fn, std::shared_ptr<std::vector<std::optional<R>>> results, std::size_t idx, Item item) {
    auto guard = co_await sem->scoped_acquire();
    if constexpr (std::is_same_v<R, std::monostate>) {
        co_await fn(item);
        (*results)[idx].emplace();
    } else {
        (*results)[idx].emplace(co_await fn(item)); // emplace: a non-assignable R is valid
    }
}

} // namespace detail

/**
 * @brief Parallel map - apply function to all items concurrently
 * @tparam Range Range type
 * @tparam F Function type
 * @param items Items to process
 * @param f Function to apply
 * @param max_concurrency Maximum parallel tasks
 * @return Task with vector of results
 * @ingroup Coroutine
 */
template <typename Range, typename F>
auto
parallel_map(const Range &items, F f, size_t max_concurrency = 10)
    -> task<std::vector<detail::value_slot_t<typename std::invoke_result_t<F, typename Range::value_type>::value_type>>> {
    using result_type = std::invoke_result_t<F, typename Range::value_type>;
    // Storage type, not the raw result type: a `task<void>` mapper maps to std::monostate.
    using inner_result_type = detail::value_slot_t<typename result_type::value_type>;

    // sem + results are co-owned (shared_ptr) with the detached workers: if this
    // coordinator frame is destroyed while parked at join_all() below (a when_any /
    // with_deadline loser, or actor-scope cancellation), workers still in flight keep the
    // storage alive rather than writing through a freed frame local (use-after-free).
    auto            sem     = std::make_shared<semaphore>(max_concurrency);
    auto            results = std::make_shared<std::vector<std::optional<inner_result_type>>>(items.size());
    coroutine_scope scope;

    size_t i = 0;
    for (const auto &item : items) {
        scope.spawn(detail::parallel_map_worker(sem, f, results, i, item));
        ++i;
    }

    co_await scope.join_all();

    std::vector<inner_result_type> final_results;
    final_results.reserve(results->size());
    for (auto &opt : *results) {
        if (opt) {
            final_results.push_back(std::move(*opt));
        }
    }

    co_return final_results;
}

} // namespace qb::io::async

#endif // QB_IO_ASYNC_COROUTINE_SCOPE_H
