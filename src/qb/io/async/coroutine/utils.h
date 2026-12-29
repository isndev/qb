/**
 * @file qb/io/async/coroutine/utils.h
 * @brief Utility functions for coroutine operations
 *
 * Convenience functions for common coroutine await operations.
 *
 * QUICK START GUIDE:
 * ==================
 *
 * 1. Create a coroutine:
 * @code
 * qb::io::async::task<int> fetch_data() {
 *     co_await qb::io::async::sleep(std::chrono::milliseconds(100));
 *     co_return 42;
 * }
 * @endcode
 *
 * 2. Spawn it on the scheduler:
 * @code
 * auto run = []() -> qb::io::async::task<void> { std::printf("%d\n", co_await fetch_data()); };
 * qb::io::async::coro_scheduler().spawn(run);  // it takes a task<void>, or a callable that returns one
 * @endcode
 *
 * 3. Run the event loop:
 * @code
 * qb::io::async::run_for(std::chrono::seconds(1));
 * @endcode
 *
 * COMMON PATTERNS:
 * ================
 *
 * Delay/Sleep:
 * @code
 * co_await sleep(100ms);  // Suspend for 100ms
 * @endcode
 *
 * Wait for I/O:
 * @code
 * co_await wait_readable(fd);   // Wait until fd has data
 * co_await wait_writable(fd);   // Wait until fd can accept data
 * @endcode
 *
 * Spawn Child Coroutines:
 * @code
 * task<void> parent() {
 *     auto child = child_coroutine();
 *     coro_scheduler().spawn(std::move(child));
 *     co_await sleep(100ms);  // Continue parent execution
 * }
 * @endcode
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

#ifndef QB_IO_ASYNC_COROUTINE_UTILS_H
#define QB_IO_ASYNC_COROUTINE_UTILS_H

#include <chrono>
#include <optional>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <qb/system/time.h> // qb::duration
#include "awaiter.h"
#include "../listener.h"

namespace qb::io::async {

/**
 * @brief Suspend coroutine for a duration
 *
 * Creates a timer_awaiter that resumes the coroutine after the specified time.
 *
 * Usage:
 * @code
 * qb::io::async::task<void> delay() {
 *     co_await qb::io::async::sleep(std::chrono::seconds(1));
 *     std::cout << "One second later\n";
 * }
 * @endcode
 *
 * @param duration The time to sleep
 * @return timer_awaiter that suspends until duration elapses
 * @ingroup Coroutine
 */
inline timer_awaiter
sleep(qb::duration duration) {
    // The thread's listener's event loop -- the one listener::current.run() pumps -- never libev's default loop
    return timer_awaiter{duration, detail::thread_listener_loop()};
}

/**
 * @brief Suspend until socket is readable
 *
 * Resumes the coroutine when the file descriptor has data available.
 *
 * Usage:
 * @code
 * qb::io::async::task<void> read_data(int fd) {
 *     co_await qb::io::async::wait_readable(fd);
 *     // fd now has data available
 *     char buffer[1024];
 *     ssize_t n = read(fd, buffer, sizeof(buffer));
 * }
 * @endcode
 *
 * @param fd The file descriptor to wait on
 * @return socket_awaiter that suspends until readable
 * @ingroup Coroutine
 */
inline socket_awaiter
wait_readable(int fd) {
    // Use the listener's event loop for consistency with sleep()
    return socket_awaiter{fd, EV_READ, detail::thread_listener_loop()};
}

#if defined(_WIN32)
inline socket_awaiter
wait_readable(uintptr_t handle) {
    return socket_awaiter{handle, EV_READ, detail::thread_listener_loop()};
}
#endif

/**
 * @brief Suspend until socket is writable
 *
 * Resumes the coroutine when the file descriptor can accept data.
 *
 * Usage:
 * @code
 * qb::io::async::task<void> write_data(int fd, const std::string& data) {
 *     co_await qb::io::async::wait_writable(fd);
 *     // fd now ready for writing
 *     write(fd, data.c_str(), data.size());
 * }
 * @endcode
 *
 * @param fd The file descriptor to wait on
 * @return socket_awaiter that suspends until writable
 * @ingroup Coroutine
 */
inline socket_awaiter
wait_writable(int fd) {
    // Use the listener's event loop for consistency with sleep()
    return socket_awaiter{fd, EV_WRITE, detail::thread_listener_loop()};
}

#if defined(_WIN32)
inline socket_awaiter
wait_writable(uintptr_t handle) {
    return socket_awaiter{handle, EV_WRITE, detail::thread_listener_loop()};
}
#endif

/**
 * @brief Suspend until socket is readable or writable
 *
 * Resumes when either condition is met, or when the loop gives the descriptor up. A wait kept in a local tells which:
 * @code
 * auto wait = qb::io::async::wait_for_io(fd, EV_READ | EV_WRITE);
 * co_await wait;
 * if (wait.revents_ & EV_READ) { ... } // EV_WRITE and EV_ERROR the same
 * @endcode
 *
 * @param fd The file descriptor
 * @param events EV_READ, EV_WRITE, or EV_READ | EV_WRITE
 * @return socket_awaiter
 * @ingroup Coroutine
 */
inline socket_awaiter
wait_for_io(int fd, int events) {
    return socket_awaiter{fd, events, detail::thread_listener_loop()};
}

#if defined(_WIN32)
inline socket_awaiter
wait_for_io(uintptr_t handle, int events) {
    return socket_awaiter{handle, events, detail::thread_listener_loop()};
}
#endif

/**
 * @brief Get reference to the current thread's coroutine scheduler
 *
 * Returns the listener's scheduler so that spawn, timers, and run_ready()
 * all use the same scheduler and event loop. Creates the scheduler on
 * first access.
 *
 * Usage:
 * @code
 * qb::io::async::task<void> spawn_another() {
 *     auto other_task = some_other_coroutine();
 *     qb::io::async::coro_scheduler().spawn(std::move(other_task));
 *     co_return;
 * }
 * @endcode
 *
 * @return Reference to the listener's CoroutineScheduler
 * @ingroup Coroutine
 */
inline CoroutineScheduler &
coro_scheduler() {
    // The thread's listener's scheduler, always. The thread's record names it while it exists; the listener is
    // asked only to create it (and bind it as current) -- or to refuse, once the thread's loop is gone.
    if (CoroutineScheduler *const sched = detail::thread_loop().scheduler) [[likely]]
        return *sched;
    return listener::current.coro_scheduler();
}

/**
 * @brief Run the event loop for a duration
 *
 * Convenience function to run the event loop with coroutine support.
 *
 * @param duration Maximum time to run
 * @ingroup Coroutine
 */
inline void
run_for(qb::duration duration) {
    ensure_not_inside_ready_drain("run_for()");
    auto end = std::chrono::steady_clock::now() + duration;
    // Process any already-queued coroutines (e.g. from spawn) before the timed loop
    if (listener::current.has_coro_scheduler()) {
        listener::current.coro_scheduler().run_ready();
    }
    while (std::chrono::steady_clock::now() < end) {
        const auto remaining = end - std::chrono::steady_clock::now();
        if (remaining <= std::chrono::steady_clock::duration::zero())
            break;

        // Run event loop (listener::run does run_ready() after _loop.run())
        std::size_t processed = 0;
        for (int i = 0; i < 16 /*max event loop drain iterations*/; ++i) {
            listener::current.run(EVRUN_NOWAIT);
            processed += listener::current.nb_invoked_event();
            if (!listener::current.has_coro_scheduler() || !listener::current.coro_scheduler().has_ready()) {
                break;
            }
        }

        // A turn that ran nothing parks the loop in its backend wait until a watcher fires or
        // the deadline, 1 ms at most: a timer fires at its delay and a socket is read at poll
        // latency (Huly QB-1103). This replaces a blind `sleep_for(1ms)` taken only while no
        // event was registered -- 1-2.5 ms on Windows -- and a hot spin for the whole duration
        // once one was.
        if (!processed) {
            constexpr qb::duration cap{std::chrono::milliseconds(1)};
            const auto             left = std::chrono::duration_cast<qb::duration>(remaining);
            listener::current.run_once_for(left < cap ? left : cap);
        }
    }

    // Drain any remaining ready coroutines
    if (listener::current.has_coro_scheduler()) {
        listener::current.coro_scheduler().run_ready();
    }
    listener::current.relay_break(); // a break asked under this pump is the run's to hear (`listener::break_one()`)
}

/**
 * @brief Execute a coroutine synchronously (blocking until completion)
 *
 * Runs a coroutine to completion, blocking the current thread until it finishes.
 * Useful for bridging synchronous code (like test SetUp) with coroutine APIs.
 *
 * Usage:
 * @code
 * // In test SetUp:
 * void SetUp() override {
 *     async::init();
 *     if (!run_sync(redis.connect()))
 *         throw std::runtime_error("Connection failed");
 * }
 *
 * // With return value:
 * auto reply = run_sync(redis.get("key"));
 * @endcode
 *
 * It pumps the thread's loop until the awaitable completes, and that pump is a loop turn like any other: called
 * from a watcher's handler or from a deferred callback, it dispatches the other handlers and runs the other
 * deferred callbacks while the caller is on the stack (`listener::defer()`). Since 3.4 that includes the deferred
 * callbacks when the caller is itself one: until then a `run_sync()` there waited for ever for an awaitable that a
 * deferred callback completes -- a connect refused at once is one (Huly QB-1246). Not from a coroutine the scheduler
 * is resuming: it throws `std::logic_error`, after an assertion in a debug build.
 *
 * @tparam Awaitable The awaitable type (task, connect_awaiter, etc.)
 * @param awaitable The awaitable to execute
 * @return The result of the awaitable
 * @ingroup Coroutine
 */
template <typename Awaitable>
auto
run_sync(Awaitable &&awaitable)
    -> std::conditional_t<std::is_void_v<decltype(std::declval<std::remove_cvref_t<Awaitable>>().await_resume())>, void,
                          std::remove_cvref_t<decltype(std::declval<std::remove_cvref_t<Awaitable>>().await_resume())>> {
    ensure_not_inside_ready_drain("run_sync()");
    using raw_awaitable = std::remove_cvref_t<Awaitable>;
    using return_type   = decltype(std::declval<raw_awaitable>().await_resume());
    using value_type    = std::remove_cvref_t<return_type>;

    // Capture awaitable by reference: some awaiters are non-movable (e.g. redis_awaiter holds
    // Reply with deleted copy/move). Caller prvalues (run_sync(redis.flushall())) live until
    // run_sync returns, so the reference is valid for the pump loop.
    // Return type is explicit value (not decltype(auto)): `return std::move(*optional)` can deduce
    // an rvalue reference into the optional's storage and dangle after this function returns.
    auto pump = [](bool &done) {
        while (!done) {
            bool has_ready = listener::current.has_coro_scheduler() && listener::current.coro_scheduler().has_ready();
            if (has_ready) {
                for (int i = 0; i < 16 && !done; ++i) {
                    listener::current.run(EVRUN_NOWAIT);
                    if (!listener::current.has_coro_scheduler() || !listener::current.coro_scheduler().has_ready())
                        break;
                }
            } else {
                // A pass with nothing ready parks the loop in its backend wait, ended at poll
                // latency by the watcher the awaitable waits on; the 1 ms cap bounds a wait no
                // watcher ends. The `run(EVRUN_NOWAIT)` + blind `sleep_for(1ms)` this replaces
                // resumed every awaited I/O at least 1 ms late -- 1-2.5 ms on Windows (Huly
                // QB-1103). A bare EVRUN_ONCE was avoided here because a timerfd build computes
                // MAX_BLOCKTIME2 (~10^6 s) while timercnt == 0; the cap timer is a heap timer,
                // so that wait is never computed.
                listener::current.run_once_for(std::chrono::milliseconds(1));
            }
        }
    };

    if constexpr (std::is_void_v<return_type>) {
        bool               done = false;
        std::exception_ptr error;
        coro_scheduler().spawn([&awaitable, &done, &error]() -> task<void> {
            try {
                co_await awaitable;
            } catch (...) {
                error = std::current_exception();
            }
            done = true;
        });
        pump(done);
        listener::current.relay_break(); // a break asked under this pump is the run's to hear (`listener::break_one()`)
        if (error) {
            std::rethrow_exception(error);
        }
    } else {
        std::optional<value_type> result;
        bool                      done = false;
        std::exception_ptr        error;
        coro_scheduler().spawn([&awaitable, &result, &done, &error]() -> task<void> {
            try {
                // emplace, not assign: a move-constructible, non-assignable result (a lock or permit
                // guard) is a valid result -- the slot is empty, there is nothing to assign over.
                result.emplace(co_await awaitable);
            } catch (...) {
                error = std::current_exception();
            }
            done = true;
        });
        pump(done);
        listener::current.relay_break();
        if (error) {
            std::rethrow_exception(error);
        }
        return std::move(*result);
    }
}

/**
 * @brief Keep a coroutine's by-value parameter copy in its frame, at the parameter's own alignment.
 * @ingroup Async
 * @tparam T The parameter type (deduced).
 * @param copy The parameter, named as declared — call this before the coroutine's first suspension.
 * @details A shield against an LLVM defect. Clang before 22, on an ABI that passes a large trivially
 *          copyable argument `byval` (x86-64 SysV: Linux, macOS on Intel), folds a coroutine parameter
 *          copy that the body never writes back into the caller's argument slot, then spills that slot
 *          into the coroutine frame at the natural alignment of the LLVM struct type (8) while every
 *          read of it keeps the C++ alignment — 64 for a `qb::Event`. The first aligned vector copy
 *          out of the slot faults whenever the slot's frame offset is not a multiple of the vector
 *          width the copy uses (LLVM issue #159571, fixed by PR #159765, first shipped in LLVM 22).
 *          The memory-operand asm barrier below makes the copy a written, escaped object: the optimiser
 *          keeps it and the frame lays it out at its declared alignment. The asm emits no instruction;
 *          the copy costs what the spill cost, plus one 64-byte stack copy the optimiser used to forward
 *          when a pattern hands the request to an inner coroutine. GCC and MSVC build parameter copies
 *          as frame members at their own alignment; clang-cl passes them by reference (Windows ABI).
 * @note Every `qb::ask*` pattern coroutine calls it on its request. A user coroutine that takes an event by
 *       value and does not assign to it before its first `co_await` should do the same while it has
 *       to build with clang older than 22.
 */
template <typename T>
inline void
pin_frame_copy(T &copy) noexcept {
    static_assert(!std::is_const_v<T>, "pin_frame_copy takes the parameter copy itself, never a const view of it");
#if defined(__clang__) && !defined(_MSC_VER)
    __asm__ __volatile__("" : "+m"(copy));
#else
    (void) copy;
#endif
}

namespace detail {

/**
 * @brief The lease on a detached worker coroutine: what ends the worker once nothing can use it any more (Huly QB-289,
 *        QB-981).
 * @details A primitive that runs a coroutine apart from the handles it hands out -- `async_stream::backpressure()`'s
 *          filler, `async_stream::debounce()`'s producer, `make_pipeline()`'s worker -- gives that coroutine to the
 *          scheduler, not to the handles: left alone, it ends with its source, or it parks for the life of the thread
 *          with everything it captured. The handles own this lease instead -- one object, shared by every copy of them
 *          -- and the worker holds only its slot. When the last handle goes, the lease destroys the worker wherever it
 *          is parked (`CoroutineScheduler::cancel_spawned()`): its awaiters retract their claims, its destructors run,
 *          and nothing resumes it.
 *
 *          The worker takes a `slot_guard` as its parameter, from `slot()`, and moves it into a local first; the guard
 *          clears the slot when the worker ends -- normally, before its `final_suspend` frees the frame, or destroyed
 *          parked or before it ever ran -- so the lease never hands `cancel_spawned()` the address of a freed frame,
 *          which another coroutine may already occupy. The slot is shared because either side may go first.
 *
 *          Same thread only, like the scheduler. The lease must not end from inside the worker itself (a callable the
 *          worker runs dropping the last handle): `cancel_spawned()` never destroys the running coroutine. With no
 *          scheduler left (thread teardown) the worker's frame went with it, and `end()` does nothing.
 */
class worker_lease {
public:
    /// The worker's end of the lease: the worker's PARAMETER, built from `slot()` at the call, so it clears the slot
    /// even when the frame is destroyed before it ever ran -- by `reset_coro_scheduler()` or `recycle_coro_scheduler()`
    /// between the spawn and the first `run_ready()`, after which the lease's `end()` reclaimed whatever frame the pool
    /// had placed at that address since (Huly QB-1238). The worker moves it into a local first in its body, so the slot
    /// is cleared when the body ends, before `final_suspend` frees the frame. A moved-from guard clears nothing.
    class slot_guard {
    public:
        slot_guard() noexcept = default;
        slot_guard(std::shared_ptr<std::coroutine_handle<>> slot) noexcept // implicit: the worker's parameter, from slot()
            : _slot(std::move(slot)) {}
        slot_guard(slot_guard &&other) noexcept
            : _slot(std::move(other._slot)) {}

        slot_guard(const slot_guard &)            = delete;
        slot_guard &operator=(const slot_guard &) = delete;

        ~slot_guard() {
            if (_slot)
                *_slot = {};
        }

    private:
        std::shared_ptr<std::coroutine_handle<>> _slot;
    };

    worker_lease()                                = default;
    worker_lease(const worker_lease &)            = delete;
    worker_lease &operator=(const worker_lease &) = delete;

    ~worker_lease() {
        end();
    }

    /// The slot to hand the worker coroutine, as its `slot_guard` parameter.
    [[nodiscard]] const std::shared_ptr<std::coroutine_handle<>> &
    slot() const noexcept {
        return _slot;
    }

    /// Spawns `worker` -- a coroutine created with `slot()` -- on this thread's scheduler, and keeps its handle.
    void
    start(task<void> &&worker) {
        *_slot = coro_scheduler().spawn_tracked(std::move(worker));
    }

    /// Destroys the worker wherever it waits, unless it has already ended. Idempotent.
    void
    end() noexcept {
        if (auto h = std::exchange(*_slot, {}))
            detail::cleanup_cancel_spawned(h);
    }

private:
    std::shared_ptr<std::coroutine_handle<>> _slot = std::make_shared<std::coroutine_handle<>>();
};

} // namespace detail

} // namespace qb::io::async

#endif // QB_IO_ASYNC_COROUTINE_UTILS_H
