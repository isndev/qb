/**
 * @file qb/io/async/coroutine/scheduler.h
 * @brief Coroutine scheduler for libev integration
 *
 * Manages coroutine execution and lifecycle, tracks ready coroutines, and integrates
 * with the libev event loop for efficient suspend/resume operations.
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

#ifndef QB_IO_ASYNC_COROUTINE_SCHEDULER_H
#define QB_IO_ASYNC_COROUTINE_SCHEDULER_H

#include <algorithm>
#include <cassert>
#include <coroutine>
#include <cstdint>
#include <cstdlib>
#include <iosfwd>
#include <memory>
#include <new>
#include <utility>
#include <string>
#include <string_view>
#include <vector>
#include <qb/ev/ev++.h>
#include <qb/system/time.h> // qb::duration (parked_coroutine::age)
#include <qb/utility/branch_hints.h>
// Same guard as qb/io/async/event/base.h: ev.h's fallback lookup for the generated ev_config.h is
// __has_include-guarded, so a missing include path silently flips EV_MULTIPLICITY from 1 to 4 and
// desynchronises every ev_* prototype from the compiled libqev.a. Fail loudly instead.
#if !defined(EV_MULTIPLICITY) || (EV_MULTIPLICITY) != 1
#error "qb: libev configuration header not reached (EV_MULTIPLICITY != 1). qb::io's exported \
QB_EV_CONFIG_H=<qb/ev/ev_config.h> definition, or the include directory carrying it, is missing."
#endif
// No <mutex>, no atomics: the scheduler is strictly mono-thread. Every
// caller — libev callbacks, coroutine bodies after `resume()`, awaiters'
// `await_suspend`, or `schedule_via_current` — runs on the VirtualCore
// (or listener) thread that owns this scheduler. The scheduler once replaced
// the original lock-free MPSC queue by a plain `std::deque` (no atomics, no
// cache-line contention, ~2x less overhead on `schedule_resume -> pop`); the
// deque and the three `std::unordered_set`s beside it are now a ring buffer
// and flat open-addressing sets, so a steady-state resume allocates nothing
// on any standard library (MSVC's deque block held ONE 16-byte item).
// <atomic> kept only for #ifdef QB_DEBUG_COROUTINES next_id in task.h.

/** Enable scheduler/listener lifecycle debug traces (destructor, register_suspended, clear, reset).
 *  Build with -DQB_DEBUG_CORO_LIFECYCLE=1 to trace teardown and suspended counts. */
#include <cstdio>
#if (defined(QB_DEBUG_SCOPE) && QB_DEBUG_SCOPE) || (defined(QB_DEBUG_CORO_LIFECYCLE) && QB_DEBUG_CORO_LIFECYCLE)
// Standard C++20 __VA_OPT__ elides the comma when no trailing args are passed
// (MSVC needs the conformant preprocessor /Zc:preprocessor, enabled by qb's build).
#define QB_SCHED_TRACE(fmt, ...) std::fprintf(stderr, "[sched] " fmt "\n" __VA_OPT__(, ) __VA_ARGS__)
#else
#define QB_SCHED_TRACE(fmt, ...) ((void) 0)
#endif

// Include task.h for spawn() implementation - must be after CoroutineScheduler declaration
#include "task.h"

namespace qb::io::async {

class CoroutineScheduler;
template <typename T>
class channel;

namespace detail {
/**
 * @brief The cold path of every "no scheduler bound on this thread yet" case: binds the thread's `listener::current`
 *        scheduler (creating it) as the current one, and returns it; defined in `listener.cpp`. A continuation queued
 *        before anything bound one used to land in a scheduler nobody pumps or be dropped; binding the LISTENER's gives it
 *        to the loop that drains it -- and a core that never runs a coroutine never gets a scheduler or asks one for work.
 */
CoroutineScheduler &bind_thread_scheduler();
void                prepare_thread_scheduler();
void                spawn_called(CoroutineScheduler &scheduler, std::string_view name, task<void> &&owner);

/// Where this thread's `listener::current` stands: the listener whose loop every awaiter of qb arms its watcher on,
/// and which owns the thread's scheduler.
enum class thread_loop_phase : unsigned char {
    unborn, ///< never constructed on this thread
    alive,  ///< constructed, its destructor not yet at its end; its loop is built on the first use that needs one
    gone,   ///< destroyed: nothing pumps this thread any more
};

/// Where a core keeps what it counts as it runs the program's code: registered in its thread's record once, when the core
/// starts, and read by `current_run()`.
struct core_runs_t {
    std::uint64_t const *events; ///< the events it received: one more once an event's handlers have returned
    std::uint64_t const *passes; ///< the passes of its loop
    std::uint64_t const
                      *others; ///< what neither counts: an actor it builds as it starts, ends the activation of, replays an event to, destroys
    void const *const *callback; ///< the entry of the tick callback it runs or ran last
    std::size_t const *handler;  ///< of a broadcast event, the place of the handler it runs or ran last
};

/**
 * @brief What a thread knows of its own `listener::current` without touching it (Huly QB-1246).
 * @details Trivially destructible on purpose, like `live_schedulers_t`: it is read after every thread_local
 *          destructor of its thread, and by the destructors of objects with static storage, which run after the
 *          main thread's thread-locals -- when the listener itself may not be read any more. The listener keeps it
 *          in step: `owner` and `phase` from its constructor, `raw` when it builds its loop, `scheduler` when it
 *          creates and when it destroys its scheduler, and `phase` again at the end of its destructor. It serves
 *          twice. It is the DOOR: once the phase is `gone`, a wake, the hand-over of a completed frame and a
 *          cleanup are dropped, and a request that needs the scheduler or the loop stops the process on one line
 *          that names it (`refuse_after_thread_loop()`). And it is the FAST PATH: `coro_scheduler()`, `sleep()`,
 *          the `wait_*()` family, the timed channel operations, the timeouts and qb-core's `ask` read the thread's
 *          scheduler and loop here, with no thread_local that has a destructor on the way.
 */
struct thread_loop_t {
    void const         *owner;          ///< the thread's `listener::current`; once it is gone, COMPARED, never followed
    struct ev_loop     *raw;            ///< its loop, from the moment it is built to the listener's destructor; else null
    void const         *serving;        ///< `owner` for as long as `raw` stands: one comparison says "mine, built, alive"
    CoroutineScheduler *scheduler;      ///< its scheduler, from its creation to its destruction; else null
    std::uint64_t       init_running;   ///< the id of the actor whose `onInit()` its core is resuming by hand, its first part; else 0
    unsigned            inline_resumes; ///< coroutines of this thread being resumed outside a `run_ready()` drain, that one aside
    thread_loop_phase   phase;
    core_runs_t const  *core_runs; ///< the counters of the core this thread runs; null off a core
    void               *run_of;    ///< the listener whose `run()` with no flag is the innermost on this thread's stack; else null

    /// A coroutine of this thread is being resumed outside a `run_ready()` drain: an `onInit()`, or an `ask` reply's.
    [[nodiscard]] bool
    resuming_inline() const noexcept {
        return init_running != 0 || inline_resumes != 0;
    }
};

QB_ABI_ANCHOR inline thread_loop_t &
thread_loop() noexcept {
    thread_local thread_loop_t state{};
    return state;
}

/**
 * @brief Names the run of the program's code a core is in: equal all through one handler's handling of an event, one tick
 *        callback, one actor's first part of `onInit()`, one actor's destruction, and never equal in two (Huly QB-1284).
 * @details A module that owes what it finds inside a call to what is chained on that call takes the mark there and compares
 *          it later: the same mark, the same run. It reads what the core keeps for itself, or writes on a path that is
 *          cold: an event to one actor, a tick callback and a pass pay nothing for it. What it does not tell apart is what
 *          runs in the core's turn of its loop -- a watcher, a deferred callback, a coroutine --, which the listener counts
 *          (`total_events_processed()`). Off a core every mark is equal: the thread runs none to tell one run from the next.
 */
struct run_mark {
    std::uint64_t count    = 0;       ///< the events, the passes and the others, each of which only grows
    void const   *callback = nullptr; ///< tells apart the callbacks of one tick phase, which counts nothing
    std::size_t   handler  = 0;       ///< tells apart the handlers of one broadcast event, which is counted once
    std::uint64_t init     = 0;       ///< tells an `onInit()` from another, and from what adds its actor
    unsigned      resumes  = 0;       ///< tells a coroutine resumed by hand, a reply's, from what resumes it
    friend bool   operator==(run_mark const &, run_mark const &) = default;
};

[[nodiscard]] inline run_mark
current_run() noexcept {
    thread_loop_t const &thread = thread_loop();
    if (thread.core_runs == nullptr)
        return {};
    core_runs_t const &runs = *thread.core_runs;
    return {*runs.events + *runs.passes + *runs.others, *runs.callback, *runs.handler, thread.init_running, thread.inline_resumes};
}

/// The thread's `listener::current` is destroyed: nothing will pump this thread again.
[[nodiscard]] inline bool
thread_loop_gone() noexcept {
    return thread_loop().phase == thread_loop_phase::gone;
}

/// `listener` is this thread's `listener::current`, and it is destroyed. Reads the record alone: nothing of the
/// listener may be read then.
[[nodiscard]] inline bool
is_gone_thread_listener(void const *listener) noexcept {
    thread_loop_t const &state = thread_loop();
    return state.phase == thread_loop_phase::gone && state.owner == listener;
}

/// A request that cannot be served once the thread's loop is gone -- for the thread's scheduler or its loop, to
/// suspend, to spawn, to register an event, to run -- stops the process with one line that names `request`;
/// defined in `listener.cpp`. Until 3.4 such a request read the destroyed listener and its freed loop. What only
/// hands something over never gets here: it is dropped (`schedule_via_current()`, `defer_frame_destruction()`,
/// `detail::cleanup_scheduler()`, `listener::release()`, `listener::defer()`).
[[noreturn]] void refuse_after_thread_loop(char const *request) noexcept;

/// The named stop of a listener that one of its own deferred callbacks destroyed, when that callback returns into the
/// drain that ran it (Huly QB-1246): that drain, and the `run()` it returns to, read the listener. Out of line and
/// defined in listener.cpp, like the stop above: it names no member, for there is none left to read.
[[noreturn]] void refuse_listener_destroyed_under_its_drain() noexcept;

/// The one line of a `listener::reset_coro_scheduler()` that cannot be served -- asked while one of that scheduler's
/// coroutines is executing. Written to `stderr` with `fputs`, as the named stop is.
void report_refused_scheduler_reset(void const *scheduler) noexcept;

/**
 * @brief For its lifetime, a coroutine of this thread is being resumed OUTSIDE a `run_ready()` drain: inline, by the
 *        handler that routed its `ask` reply (`ask_awaiter::deliver_thunk`). The core says it of an `onInit()` by naming
 *        its actor (`thread_loop_t::init_running`).
 * @details A teardown reached from that coroutine -- `exit()` in its body ends the thread's listener -- then finds a
 *          frame executing, exactly as under a drain, and the scheduler that owns it destroys nothing
 *          (`CoroutineScheduler::must_abandon()`): without the mark it destroyed the frame that was running.
 */
class inline_resume_scope {
public:
    inline_resume_scope() noexcept {
        ++thread_loop().inline_resumes;
    }
    ~inline_resume_scope() {
        --thread_loop().inline_resumes;
    }
    inline_resume_scope(inline_resume_scope const &)            = delete;
    inline_resume_scope &operator=(inline_resume_scope const &) = delete;
};

// Huly QB-1220, defined at the end of this file: the schedulers alive here.
void                      forget_frame_on_every_scheduler(std::coroutine_handle<> handle) noexcept;
QB_ABI_ANCHOR inline void track_live_scheduler(CoroutineScheduler *scheduler, bool alive) noexcept;
QB_ABI_ANCHOR inline bool is_live_scheduler(CoroutineScheduler const *scheduler) noexcept;
QB_ABI_ANCHOR inline bool built_on_this_thread(CoroutineScheduler const *scheduler) noexcept;
[[nodiscard]] inline bool resuming_one_of_its_own(CoroutineScheduler const &scheduler) noexcept;
} // namespace detail

/**
 * @brief Manages coroutine execution and lifecycle
 *
 * The CoroutineScheduler is responsible for:
 * - Tracking coroutines ready to resume
 * - Managing coroutine spawning and completion
 * - Integrating with the libev event loop
 * - Providing thread-local scheduler access
 *
 * Each thread (VirtualCore) has its own scheduler instance.
 *
 * USAGE GUIDELINES:
 * ================
 *
 * Spawning Coroutines:
 * @code
 * auto t = my_coroutine();
 * qb::io::async::coro_scheduler().spawn(std::move(t));
 * @endcode
 *
 * Running Ready Coroutines:
 * @code
 * qb::io::async::coro_scheduler().run_ready();  // Process all ready coroutines
 * @endcode
 *
 * Checking Active Coroutines:
 * @code
 * size_t active = qb::io::async::coro_scheduler().active_count();
 * @endcode
 *
 * CRITICAL: Ownership Semantics
 * ==============================
 * - spawn() takes ownership of the coroutine handle
 * - Spawned coroutines run to completion even if the original task is destroyed
 * - schedule_resume() does NOT take ownership (used for continuations)
 *
 * Thread Safety:
 * ================================
 * - **Strictly mono-thread.** One `CoroutineScheduler` instance belongs to
 *   exactly one thread: the VirtualCore worker thread or the listener's
 *   I/O thread that constructed it. Every entry point (`spawn`,
 *   `schedule_resume`, `enqueue_for_later`, `run_ready`, dtor) assumes
 *   that thread.
 * - Pushing from a **different** thread is undefined behavior. A call that
 *   must run on another thread is `offload(fn, args...)` (offload.h): it
 *   resumes the coroutine back on this thread. Any other cross-thread wake-up
 *   posts a message via the `Actor` mailbox, qb-core's dedicated MPSC path.
 * - Internally: `ready_queue_` is a growable ring buffer of `ready_item`
 *   (no atomics, no mutex), `in_flight_`, `owned_frames_` and
 *   `suspended_coroutines_` use open-addressing `detail::flat_ptr_set`s —
 *   none of them allocates on the steady-state resume path.
 * - A `run_ready()` nested in a drain resumes nothing and returns 0 (see the
 *   `in_run_ready_` guard inside the implementation).
 * - Use separate scheduler instances per thread.
 *
 * @ingroup Coroutine
 */
namespace detail {
// A spare is raw storage. Only the buffer that takes it writes any of its pages.
template <typename T>
struct wake_buffer {
    T          *data     = nullptr;
    std::size_t capacity = 0;

    wake_buffer()                               = default;
    wake_buffer(wake_buffer const &)            = delete;
    wake_buffer &operator=(wake_buffer const &) = delete;
    ~wake_buffer() {
        ::operator delete[](data);
    }

    void
    prepare(std::size_t active, std::size_t required, std::size_t minimum) {
        if (active >= required) {
            if (data) {
                ::operator delete[](std::exchange(data, nullptr));
                capacity = 0;
            }
            return;
        }
        if (capacity >= required)
            return;
        auto n = minimum;
        while (n < required)
            n *= 2;
        auto *next = static_cast<T *>(::operator new[](n * sizeof(T)));
        ::operator delete[](data);
        data     = next;
        capacity = n;
    }

    T *
    take(std::size_t &n) noexcept {
        n = std::exchange(capacity, 0);
        return std::exchange(data, nullptr);
    }
};

/**
 * @brief Open-addressing set of non-null pointers for the scheduler's bookkeeping.
 * @details `std::unordered_set<void*>` costs a node allocation per insert, a free per erase
 *          and a pointer chase per lookup — paid once per coroutine resume (`in_flight_`) and
 *          once per suspend (`suspended_coroutines_`). This is a flat power-of-two array with
 *          linear probing on a Fibonacci hash of the address, **backward-shift deletion** (no
 *          tombstones, so a probe never runs past the cluster it started in). It doubles at a
 *          quarter of its slots up to 8192 of them, at half past that; it never shrinks and
 *          allocates only when it doubles. `nullptr` marks an empty slot, which is why only
 *          non-null pointers are stored. Mono-thread.
 */
class flat_ptr_set {
public:
    flat_ptr_set() = default;

    void
    swap(flat_ptr_set &other) noexcept {
        std::swap(_tab, other._tab);
        std::swap(_room, other._room);
        std::swap(_mask, other._mask);
        std::swap(_shift, other._shift);
        std::swap(_count, other._count);
    }
    flat_ptr_set(const flat_ptr_set &)            = delete;
    flat_ptr_set &operator=(const flat_ptr_set &) = delete;
    ~flat_ptr_set() {
        ::operator delete[](_tab);
    }

    [[nodiscard]] std::size_t
    size() const noexcept {
        return _count;
    }
    [[nodiscard]] bool
    empty() const noexcept {
        return _count == 0;
    }
    [[nodiscard]] std::size_t
    count(void *p) const noexcept {
        return locate(p) != npos ? 1 : 0;
    }

    // `insert()` and `erase()` are forced inline on GCC and Clang (`QB_GNU_ALWAYS_INLINE`, the idiom of Huly
    // QB-1225): every resume passes through one of each -- `schedule_resume()` and `run_ready()` -- and whether
    // g++ inlined them there depended on how many OTHER callers the unit had. The teardown that destroys what a
    // scheduler owns (Huly QB-1246) added callers on cold paths, and g++ 14 took `erase()` out of line in
    // `run_ready()`: +13 instructions per spawned coroutine (callgrind, `SpawnThroughput/1000`), `insert()` out
    // of line in the channels' wake path: +23 per `select`. Forced, both cells are under the base they were
    // measured against.

    /// @return `true` if `p` was inserted, `false` if it was already present (or null).
    QB_GNU_ALWAYS_INLINE bool
    insert(void *p, wake_buffer<void *> *spare = nullptr) {
        if (!p)
            return false;
        if (!has_room() && !grow(p, spare))
            return false;
        return put(p);
    }

    /// One more entry asks for no memory.
    [[nodiscard]] bool
    has_room() const noexcept {
        return _count < _room;
    }

    /// Make room for `p`, or throw with nothing changed. An entry already there needs none.
    void
    make_room(void *p, wake_buffer<void *> *spare = nullptr) {
        if (!has_room())
            (void) grow(p, spare);
    }

    /// `insert()` where there is room, or `p` is there already.
    QB_GNU_ALWAYS_INLINE bool
    put(void *p) noexcept {
        std::size_t i = home(p);
        for (;; i = (i + 1) & _mask) {
            void *const s = _tab[i];
            if (!s)
                break;
            if (s == p)
                return false;
        }
        _tab[i] = p;
        ++_count;
        return true;
    }

    /// @return The number of elements removed (0 or 1), like `std::unordered_set::erase`.
    QB_GNU_ALWAYS_INLINE auto
    erase(void *p) noexcept -> std::size_t {
        std::size_t i = locate(p);
        if (i == npos)
            return 0;
        // Backward shift: pull every later entry of the same probe cluster one step back if
        // its home slot lies at or before the hole, so the cluster stays gap-free.
        for (std::size_t j = i;;) {
            j             = (j + 1) & _mask;
            void *const s = _tab[j];
            if (!s)
                break;
            const std::size_t k = home(s);
            if (((i - k) & _mask) < ((j - k) & _mask)) {
                _tab[i] = s;
                i       = j;
            }
        }
        _tab[i] = nullptr;
        --_count;
        return 1;
    }

    void
    use_reserve(wake_buffer<void *> &spare) noexcept {
        if (_count == _room && spare.capacity > slots()) {
            std::size_t n;
            auto      **next = spare.take(n);
            install(next, n);
        }
    }

    void
    prepare(wake_buffer<void *> &spare, std::size_t bound) const {
        spare.prepare(slots(), slots_for(bound), 32);
        assert(_room >= bound || room_of(spare.capacity) >= bound);
    }

    void
    clear() noexcept {
        if (_count) {
            for (std::size_t i = 0; i <= _mask; ++i)
                _tab[i] = nullptr;
            _count = 0;
        }
    }

    template <typename F>
    void
    for_each(F &&f) const {
        // An empty set keeps its capacity (it never shrinks): without this, walking it at every engine
        // teardown cost a 2048-slot scan per set for nothing (spawn-1000 +5 % on MSVC, Huly QB-985).
        if (!_count)
            return;
        for (std::size_t i = 0; i <= _mask; ++i)
            if (_tab[i])
                f(_tab[i]);
    }

private:
    static constexpr std::size_t npos  = ~std::size_t{0};
    static constexpr std::size_t small = 8192; ///< the most slots that take a quarter of their number

    [[nodiscard]] static constexpr std::size_t
    room_of(std::size_t slots) noexcept {
        return slots <= small ? slots / 4 : slots / 2;
    }
    /// The fewest slots, a power of two or more, that take `entries`.
    [[nodiscard]] static constexpr std::size_t
    slots_for(std::size_t entries) noexcept {
        return entries <= room_of(small) ? 4 * entries : std::max(2 * small, 2 * entries);
    }
    [[nodiscard]] std::size_t
    slots() const noexcept {
        return _tab ? _mask + 1 : 0;
    }

    [[nodiscard]] std::size_t
    home(void *p) const noexcept {
        // A pooled frame starts a cache line: its low bits say nothing, and left in they gather regularly spaced frames.
        const auto key = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)) >> 6;
        return static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ull) >> _shift);
    }

    [[nodiscard]] std::size_t
    locate(void *p) const noexcept {
        if (!_tab || !p)
            return npos;
        for (std::size_t i = home(p);; i = (i + 1) & _mask) {
            void *const s = _tab[i];
            if (s == p)
                return i;
            if (!s)
                return npos;
        }
    }

    QB_NOINLINE bool
    grow(void *p, wake_buffer<void *> *spare) {
        // At its bound, a duplicate needs no extra slot.
        if (count(p))
            return false;
        const std::size_t cap = slots();
        if (cap > UINT32_MAX || cap > ~std::size_t{} / (2 * sizeof(void *)))
            throw std::bad_alloc{};
        std::size_t n = cap ? cap * 2 : 32;
        void      **next;
        try {
            next = static_cast<void **>(::operator new[](n * sizeof(void *)));
        } catch (std::bad_alloc const &) {
            if (!spare || spare->capacity < n)
                throw;
            next = spare->take(n);
        }
        install(next, n);
        return true;
    }

    void
    install(void **next, std::size_t n) noexcept {
        void **const      old     = _tab;
        const std::size_t old_cap = slots();
        std::fill_n(next, n, nullptr);
        _tab   = next;
        _room  = room_of(n);
        _mask  = n - 1;
        _shift = 64;
        for (std::size_t c = n; c > 1; c >>= 1)
            --_shift;
        for (std::size_t j = 0; j < old_cap; ++j) {
            if (!old[j])
                continue;
            std::size_t i = home(old[j]);
            while (_tab[i])
                i = (i + 1) & _mask;
            _tab[i] = old[j];
        }
        ::operator delete[](old);
    }

    void        **_tab   = nullptr;
    std::size_t   _room  = 0; ///< the entries its slots take
    std::size_t   _mask  = 0;
    unsigned      _shift = 64;
    std::uint32_t _count = 0; // the admission bound fits in 31 bits
};

} // namespace detail

/**
 * @brief One parked coroutine, as `CoroutineScheduler::dump()` reports it (since 3.3, Huly QB-71).
 * @details With tracking on (`set_suspension_tracking(true)`), every coroutine suspended on an awaiter of qb has an
 *          entry -- what it waits on, for how long, and the coroutine it awaits when it awaits one -- and so does every
 *          root the scheduler owns. With tracking off, the roots and the coroutines parked on a loop watcher (a timer,
 *          a socket, an async operation, an offload) are listed, without what they wait on or since when.
 *          A record is the coroutine's LAST suspension on an awaiter of qb: one in the ready queue still shows the
 *          wait it is leaving, and one parked on an awaitable of your own shows its previous wait, unless that
 *          awaitable labels itself with `track_suspension()` (coroutine/tracking.h).
 */
struct parked_coroutine {
    void const *frame = nullptr; ///< the coroutine's frame
    std::string name;            ///< the name it was spawned with (`spawn(name, ...)`), empty otherwise
    /// what it waits on ("sleep", "io", "ask", "mutex", "task", ...), "watcher" when parked on a loop watcher unrecorded
    char const  *kind = nullptr;     ///< null: nothing recorded
    qb::duration age{};              ///< how long it has waited, when recorded
    void const  *waits_on = nullptr; ///< the coroutine it awaits, when it awaits one (kind "task", "generator next")
    bool         root     = false;   ///< spawned on this scheduler, not awaited by another coroutine
};

class CoroutineScheduler {
public:
    /**
     * @brief Construct a scheduler.
     *
     * It owns no event loop: an awaiter that suspends on libev carries the loop it arms its watcher on
     * (the thread's listener's, injected by `sleep()` / `wait_readable()`), and the scheduler only queues and resumes
     * handles. It used to take an `ev::loop_ref` defaulting to `ev::get_default_loop()`, stored and never read -- the one
     * effect of that default was to CREATE libev's global default loop from whichever core thread first hit the
     * `current()` fallback: a loop nobody pumps, and a data race against every other core's `ev_loop_destroy`, which
     * reads `ev_default_loop_ptr` (Huly QB-197, found by the io_uring-forced ThreadSanitizer run of QB-81). It is entered
     * in the thread's live schedulers until it is destroyed (Huly QB-1220).
     */
    CoroutineScheduler() {
        prepare(detail::wake_budget::bound);
        frames_to_destroy_.reserve(8); // one place at least, whatever is refused later (defer_destroy())
        next_ = std::exchange(detail::wake_budget::first, this);
        detail::track_live_scheduler(this, true);
    }

    /**
     * @brief Destructor
     *
     * Destroys every coroutine it owns -- the spawned roots, each with its chain down to the awaiter parked on a
     * watcher, whose destructor stops it -- then the frames queued and the frames completed, as `recycle()` does;
     * and again, sixteen passes at most, while a destructor it ran left it a coroutine (one that spawned on it and
     * pumped it). A frame it does not own (a task driven by hand) is its task's.
     *
     * Three orders are refused, and then it destroys NOTHING -- parked, queued and completed frames alike: the
     * coroutines it owns are counted in `abandoned_coroutine_frames_total()` and one line on `stderr` says
     * which order it was (Huly QB-84):
     *   - destroyed AFTER its thread's `listener::current` (static storage, a thread_local built before the
     *     listener): the loop its coroutines waited on is gone, and no destructor of a coroutine local is run
     *     against a thread that can run nothing any more. Destroy a scheduler before its thread's listener.
     *   - destroyed FROM INSIDE one of its own coroutines -- its `run_ready()` is on the stack, or qb-core is
     *     resuming one inline (an `ask` reply, an `onInit()`): what `exit()` in a coroutine body does. One of them is
     *     executing, and which root it belongs to is not known here (a drain resumes a leaf, not its root).
     *   - destroyed ON ANOTHER THREAD than the one that built it (static storage, and `exit()` called on a thread
     *     that is not the scheduler's): its coroutines wait on their own thread's loop, which may be running.
     * A fourth line exists for the scheduler that still owns coroutines after the sixteenth pass.
     *
     * (Until 3.4 it abandoned every parked coroutine in all orders, because of the watchers, which the destruction of a
     * frame stops; what it protected against was the first order above alone -- Huly QB-1246.)
     */
    ~CoroutineScheduler() {
        close();
        auto **link = &detail::wake_budget::first;
        while (*link && *link != this)
            link = &(*link)->next_;
        if (*link)
            *link = next_;
    }

private:
    friend class listener;
    template <typename>
    friend class channel;

    // Returning an unread channel value runs in a destructor. Activate the
    // storage already reserved for this wake without allocating a smaller
    // buffer first. Ordinary wakes retain their incremental growth policy.
    void
    prepare_return() noexcept {
        ready_queue_.use_reserve(*this);
        in_flight_.use_reserve();
    }
    friend void detail::forget_frame_on_every_scheduler(std::coroutine_handle<>) noexcept;
    friend struct detail::wake_budget;

    void
    close() {
        QB_SCHED_TRACE("~CoroutineScheduler() begin this=%p", (void *) this);
        coroutine_abandon_reason why = coroutine_abandon_reason::respawning; // what a sixteenth pass leaves
        if (must_abandon(why) || !destroy_everything_owned()) [[unlikely]]
            abandon_everything(why);
        ready_queue_.clear();
        forgotten_.clear();
        in_flight_.clear();
        drop_completed(); // what the last pass's destructors left
        detail::track_live_scheduler(this, false);
    }

    // A live address has at most one entry here. Each asynchronous system
    // block and each foreign wait supplies at most one such address. Both
    // the ring and the set cover this bound, in use or in untouched storage.
    void
    prepare(std::size_t bound) {
        ready_queue_.prepare(bound);
        in_flight_.prepare(bound);
    }

public:
    /**
     * @brief Return this scheduler to the state of a freshly constructed one, KEEPING its storage.
     * @details Destroys every frame it owns, as the destructor does and in the orders the destructor accepts, so
     *          nothing an engine spawned survives into the next one on the same thread (`start(false)` runs core 0
     *          on the caller's thread, which outlives the engine). In an order the destructor refuses -- from
     *          inside one of its own coroutines above all -- it does nothing, and says nothing: the scheduler
     *          lives on. What it keeps is memory: the ready ring, the deferred-destroy vector and the
     *          three pointer sets keep their capacity, and a set whose entries were all erased is
     *          already all-null, so the next engine's coroutines neither re-grow (rehash) nor
     *          re-zero (calloc) them. Deleting and re-creating the scheduler instead cost a fresh
     *          32 -> 2048 growth of each set per engine start: +5.8 % on a 1000-coroutine spawn
     *          (g++-14, ~64 KB zeroed and ~4 000 rehashed slots per start). Owner thread only.
     */
    void
    recycle() {
        coroutine_abandon_reason why{};
        if (!must_abandon(why)) [[likely]]
            (void) destroy_everything_owned(); // what sixteen passes of respawning destructors leave stays owned
    }

private:
    // One is the rule; two is a destructor that spawned on the dying scheduler and pumped it; a destructor that does
    // so at every pass would keep an unbounded teardown running for ever.
    static constexpr unsigned kMaxTeardownPasses = 16;

    // One of this scheduler's coroutines is executing: its own drain is on the stack, it is calling the callable of one
    // it spawns (`detail::spawn_called()`), or qb-core is resuming a
    // coroutine inline (an `ask` reply, an `onInit()`) -- and that coroutine is the thread's listener's scheduler's,
    // or the current one's. A scheduler that is neither (one the resumed coroutine built for itself) is not
    // concerned. The second half is the rule of every scheduler qb-core spawns on, not a proof: which scheduler owns
    // the frame an inline resume runs is not recorded (it would cost every reply), so a coroutine spawned by hand on
    // a third scheduler is not seen, and a CURRENT one destroyed inside such a resume abandons, or refuses a reset.
    [[nodiscard]] bool
    resuming_one_of_its_own() const noexcept {
        if (in_run_ready_ || in_spawned_call_)
            return true;
        detail::thread_loop_t const &thread = detail::thread_loop();
        return thread.resuming_inline() && (thread.scheduler == this || current_ == this);
    }
    friend bool detail::resuming_one_of_its_own(CoroutineScheduler const &scheduler) noexcept;

    // The orders in which this scheduler must not destroy the coroutines it owns (see the destructor); `why` is
    // written only when the answer is yes.
    [[nodiscard]] bool
    must_abandon(coroutine_abandon_reason &why) const noexcept {
        if (!detail::built_on_this_thread(this)) [[unlikely]] { // its coroutines are another thread's
            why = coroutine_abandon_reason::foreign_thread;
            return true;
        }
        if (resuming_one_of_its_own()) [[unlikely]] {
            why = coroutine_abandon_reason::draining;
            return true;
        }
        if (detail::thread_loop_gone()) [[unlikely]] {
            why = coroutine_abandon_reason::loop_gone;
            return true;
        }
        return false;
    }

    // Destroy every coroutine it owns: the parked roots, then the queued and the completed ones -- and again while
    // a destructor those passes ran left it one (it spawned on this scheduler and pumped it, so the new coroutine
    // parked: outside the snapshot of the pass that was running). False when it still owns some after the last pass.
    [[nodiscard]] bool
    destroy_everything_owned() {
        for (unsigned pass = 0; pass < kMaxTeardownPasses; ++pass) {
            destroy_all_suspended();
            destroy_ready_and_deferred();
            if (owned_frames_.empty()) [[likely]]
                return true;
        }
        return false;
    }

    // The refused orders of the destructor: drop everything it holds and destroy nothing. The coroutines it owned
    // are counted and reported, a root once whatever it awaits; a frame it does not own (registered by a task
    // driven by hand) is its task's and is not.
    void
    abandon_everything(coroutine_abandon_reason why) noexcept {
        const std::size_t abandoned = owned_frames_.size();
        QB_SCHED_TRACE("  abandoning %zu owned coroutine(s), NOT destroying them", abandoned);
        ready_queue_.clear(); // queued, never resumed: dropped, not destroyed
        drop_completed();     // completed, at their final suspension: their parameters are not destroyed either
        suspended_coroutines_.clear();
        in_flight_.clear();
        owned_frames_.clear();
        if (abandoned != 0)
            report_abandoned_coroutine_frames(abandoned, this, why);
    }

    // The queued and the completed frames it owns are destroyed; the bookkeeping of the others is cleared. Each
    // drain takes what is queued WHEN IT BEGINS: a frame destroyed here may spawn on this scheduler again (a
    // parameter of a coroutine that never ran, whose destructor spawns), and popped in the same drain the new frame
    // kept it running for ever. Left queued, it is the next pass's, and the passes are counted.
    void
    destroy_ready_and_deferred() {
        std::size_t ready_drained = 0;
        for (auto const end = ready_queue_.tail(); ready_queue_.before(end);) {
            ready_item item = ready_queue_.front();
            ready_queue_.pop_front();
            // Out of the queue, out of its dedup set, as in run_ready(); one forgotten while queued is skipped, unread.
            const bool live = !forgotten_.take(item.handle.address()) && in_flight_.erase(item.handle.address()) != 0;
            // Only destroy frames the scheduler owns (spawned). Non-owned entries are continuations
            // whose frame is owned by a task<T> object elsewhere — destroying them here would
            // double-free when that task's destructor runs later. Leaking a queued continuation at
            // teardown is strictly safer.
            if (live && !item.handle.done() && owned_frames_.erase(item.handle.address())) {
                QB_SCHED_TRACE("  destroy ready handle=%p", (void *) item.handle.address());
                item.handle.destroy();
            }
            ++ready_drained;
        }
        QB_SCHED_TRACE("  drained ready_queue: %zu items", ready_drained);
        (void) ready_drained;
        // Destroy the spawned frames a final run_ready() did not drain, those that waited when this began: a destruction
        // may cancel or defer another. One another live scheduler owns leaves its set (Huly QB-1243).
        std::size_t waiting = frames_to_destroy_.size();
        for (auto const *frame = completed_; frame; frame = frame->next_completed_)
            ++waiting;
        for (; waiting != 0 && has_completed(); --waiting)
            destroy_one_completed();
        // A frame still registered as suspended is not this scheduler's (destroy_all_suspended() ran first): it is
        // its task's, and its registration is dropped, unreported. The dedup set keeps what a destruction queued
        // meanwhile: forget() counts a queued frame's entry, which stays and is skipped unread by the drain.
        suspended_coroutines_.clear();
        if (ready_queue_.empty())
            in_flight_.clear();
    }

public:
    /**
     * @brief Spawn a new coroutine
     *
     * The coroutine is added to the ready queue and will be resumed
     * on the next run_ready() call. The task's handle is transferred
     * to the scheduler (ownership is taken from the task).
     *
     * CRITICAL: Ownership Transfer
     * ============================
     * - The scheduler takes ownership of the coroutine handle
     * - The spawned coroutine will run to completion even if the original
     *   task object is destroyed
     * - Always use std::move when passing the task
     *
     * Example:
     * @code
     * auto t = my_coroutine();
     * coro_scheduler().spawn(std::move(t));  // t is now empty
     * @endcode
     *
     * @param t The coroutine task to spawn (moved from)
     */
    void spawn(task<void> &&t);

    /**
     * @brief Spawn a coroutine and return its (owned) handle.
     *
     * Identical to `spawn(task<void>&&)` but hands the spawned handle back so the
     * caller can later reclaim the frame early via `cancel_spawned()` — used by
     * the cancellation combinators (`with_deadline`, `cancellable_operation`)
     * to tear down their detached timeout/runner helper the instant the awaiting
     * operation is cancelled, instead of letting it linger (parked + watcher
     * armed) until its full original duration elapses.
     *
     * @param t The coroutine task to spawn (moved from)
     * @return The spawned coroutine handle, or `{}` if `t` was empty.
     */
    std::coroutine_handle<> spawn_tracked(task<void> &&t);

    /**
     * @brief Destroy a spawned (owned) coroutine frame early.
     *
     * Reclaims a detached helper whose result is no longer needed — e.g. the
     * timeout/branch coroutine armed by `with_deadline` / `cancellable_operation`
     * once the awaiting operation has been cancelled (or resolved by another path).
     * Without this the helper stays parked on its (often long) timer until that
     * timer fires; on a thread whose `listener` is never torn down (e.g. core 0
     * running on the caller's thread via `Main::start(false)`) the frame then leaks
     * for the rest of the thread's life.
     *
     * Behaviour & safety:
     *  - **Same-thread only**, like every other entry point.
     *  - No-op unless `h` is a frame this scheduler currently OWNS (handed out by
     *    `spawn`/`spawn_tracked` and not yet reclaimed): a freed handle is not owned, so a
     *    stale handle is safe. A frame that completed is owned until the drain that frees it:
     *    it is freed here, once (callers gate on a shared "done" flag anyway).
     *  - O(1) here: it touches the frame's own entries -- owned / suspended / in-flight; completed, it leaves the
     *    list it waits in by the links it holds; a ready-queue entry stays, counted, and the drain
     *    that reaches it makes one probe of that count a pop until the last such entry is popped (at most one probe
     *    an entry of that drain) -- all BEFORE freeing the frame: no drain can resume or re-destroy it.
     *    Only a refused count-table growth needs a scan to clear the queued slot.
     *  - Destroying the frame runs the awaiter destructor it is parked on, which
     *    stops the libev watcher (timer/io) and unregisters it — no watcher leak.
     *  - Precondition: `h` must NOT be the coroutine currently executing. Call only
     *    when the helper is parked (an `on_cancel` hook fired from the kill path, an
     *    awaiter teardown) — never from inside the helper's own body. `cancel()` is
     *    driven by the actor lifecycle (kill/destroy), which runs outside the
     *    coroutine `run_ready()` drain, so this holds for the scope-cancel paths.
     *
     * @param h Handle previously returned by `spawn_tracked()`.
     */
    void
    cancel_spawned(std::coroutine_handle<> h) noexcept {
        if (!h)
            return;
        void *addr = h.address();
        // Only frames we own may be freed here: one that is not has been freed, or was never ours.
        if (owned_frames_.erase(addr) == 0)
            return;
        // Woken already (its timer fired this tick), it can sit in a ready queue and an in-flight set: this
        // scheduler's, or another's, current when its waker fired (Huly QB-1245). Scrub them before freeing it, so no
        // later run_ready() resumes a destroyed handle.
        forget(h);
        // Completed, it waits in the list of the scheduler that was current then, owned until that drain (Huly QB-1243):
        // out of it by the links it holds, whichever scheduler's it is, so no drain frees it again.
        leave_completed(h);
        if (!alone_on_its_thread()) [[unlikely]]
            scrub_elsewhere(this, h);
        // Freed now, as a reclaim always freed it, completed or not.
        h.destroy();
    }

private: // `h` out of the thread's other schedulers: queues (Huly QB-1245), ownership (QB-1243). At the end.
    static void scrub_elsewhere(CoroutineScheduler const *self, std::coroutine_handle<> h) noexcept;
    // The usual thread: this scheduler is its only one and the current one, so nobody else holds a frame. The one destroying
    // its frames, if any, is then this one too: it stands in the table to the end of its destructor, unless it found no slot.
    [[nodiscard]] bool alone_on_its_thread() const noexcept;

public:
    /**
     * @brief Scrub a handle from the scheduler's pending bookkeeping WITHOUT destroying it.
     *
     * Counterpart to `cancel_spawned()` for a frame the scheduler does **not** own — an
     * awaited inner `task<T>` frame whose owning `task<T>` object is about to destroy it.
     * `when_any` uses it to reclaim a losing branch: the branch's spawned `run_one` frame
     * is freed via `cancel_spawned()`, but the inner `task<T>` it awaited is owned by the
     * combinator's `state->tasks` and is destroyed by the `task<T>` destructor (which stops
     * any libev watcher via the inner awaiter's dtor). If that inner frame's own watcher
     * fired in the *same* `run_ready()` drain that decided the winner, it is already sitting
     * in the ready queue / in-flight set; destroying it via the `task<T>` dtor would then
     * leave a dangling handle for a later drain to pop and resume — a use-after-free. Calling
     * `forget()` first takes it out of the in-flight / suspended sets, O(1): its ready-queue entry stays, counted, and
     * the drain skips it unread -- one probe of the count a pop until the last forgotten entry is popped.
     * Only if the count table cannot grow does it scan the ring and clear the handle instead.
     *
     * Behaviour & safety:
     *  - **Same-thread only**, like every other entry point.
     *  - Never frees memory — the caller still owns the frame (via its `task<T>`) and must
     *    destroy it right after. The caller therefore always passes a currently-live handle,
     *    so there is no stale-address hazard (unlike `cancel_spawned`, which gates on
     *    ownership precisely because it is handed possibly-completed handles).
     *  - Only touches the non-owning containers (suspended / in-flight). An
     *    awaited inner task is never in `owned_frames_` nor among the completed frames (those are
     *    spawned frames), so they are intentionally left alone.
     *
     * @param h A live handle owned by a `task<T>` the caller is about to destroy.
     */
    void
    forget(std::coroutine_handle<> h) noexcept {
        if (!h)
            return;
        void *addr = h.address();
        // A merely-parked frame is in `suspended_coroutines_` only: this erase is enough for it.
        suspended_coroutines_.erase(addr);
        // Woken this tick, its ready-queue entry is counted in `forgotten_` and skipped unread by
        // the drain that reaches it, ahead of any later entry at this address -- a later frame here keeps its own place.
        if (in_flight_.erase(addr) && !forgotten_.add(addr)) [[unlikely]]
            ready_queue_.clear_last(h);
    }

    /**
     * @brief Spawn a callable (lambda/functor) as a coroutine — closure is owned.
     *
     * This overload solves the "dangling lambda" problem that arises when
     * writing `spawn(f())`: the temporary closure of `f` is destroyed as soon
     * as the call expression is evaluated, leaving the coroutine frame with a
     * dangling `this` pointer.
     *
     * By passing the callable WITHOUT invoking it, `invoke_owned` moves it
     * into a wrapper coroutine frame as a **value parameter**.  C++ guarantees
     * that function parameters are copied into the coroutine state, so the
     * callable stays alive for the entire duration of the spawned task.
     *
     * It is called there before this returns; the body of the coroutine it makes
     * starts in the loop. Refused its memory, this throws `std::bad_alloc` and
     * has spawned nothing. Any other exception of the call is the coroutine's, as
     * one of its body is. What moving `fn` throws leaves this call as it is.
     *
     * Usage:
     * @code
     * // BROKEN — lambda can dangle:
     * coro_scheduler().spawn([captured_data]() -> task<void> { ... }());
     *
     * // SAFE — pass the lambda itself, without the trailing ():
     * coro_scheduler().spawn([captured_data]() -> task<void> { ... });
     * @endcode
     *
     * @param fn Callable that returns task<void> (no arguments required)
     */
    template <typename Callable>
    requires std::invocable<Callable> && std::same_as<std::invoke_result_t<Callable>, task<void>>
             && (!std::same_as<std::decay_t<Callable>, task<void>>)
    void
    spawn(Callable fn) {
        // invoke_owned_ moves fn into its own coroutine frame (value param)
        detail::spawn_called(*this, {}, invoke_owned_(std::move(fn)));
    }

    /**
     * @brief Spawn a coroutine under a name `dump()` reports for it while it lives (since 3.3, Huly QB-71).
     * @details The name goes in this thread's tracking table, keyed by the frame, and goes with the frame (the
     *          promise destructor's one test, coroutine/tracking.h): a coroutine spawned without a name stores nothing.
     */
    void spawn(std::string_view name, task<void> &&t);

    /// The callable form of the named spawn: the closure is owned, as `spawn(Callable)` owns it.
    template <typename Callable>
    requires std::invocable<Callable> && std::same_as<std::invoke_result_t<Callable>, task<void>>
             && (!std::same_as<std::decay_t<Callable>, task<void>>)
    void
    spawn(std::string_view name, Callable fn) {
        detail::spawn_called(*this, name, invoke_owned_(std::move(fn)));
    }

    /**
     * @brief Record, on this thread, what every coroutine parked on an awaiter of qb waits on, and since when (since
     *        3.3, Huly QB-71; coroutine/tracking.h).
     * @details Off by default, and then one predictable branch at a suspension: nothing in the frame, no clock read.
     *          On, each suspension records its kind, the CPU counter's reading and, for a coroutine awaiting a task
     *          or a generator, its frame; turning it off drops every record. Per THREAD, like the scheduler itself: call it on
     *          the thread that runs the coroutines (a `VirtualCore` thread under qb-core). A coroutine of a type of
     *          your own that awaits qb's awaiters is recorded, but its destruction is not seen: its last record stays
     *          until its address is reused or tracking goes off.
     * @return false when the memory it needs was refused (tracking stays off; the same call may be made again).
     */
    bool set_suspension_tracking(bool on);

    /// Whether this thread records its suspensions.
    [[nodiscard]] static bool
    suspension_tracking() noexcept {
        return detail::suspension_tracking::on;
    }

    /**
     * @brief The coroutines parked on this thread, with what they wait on (since 3.3, Huly QB-71).
     * @details See `parked_coroutine`; the longest waits come first. A coroutine that is running when it calls `dump()`
     *          is reported with its last suspension. Call it on the scheduler's thread; it allocates and sorts
     *          the parked coroutines.
     */
    [[nodiscard]] std::vector<parked_coroutine> dump() const;

    /// `dump()`, written one chain per line: each root followed by the coroutines it waits through, then the parked
    /// coroutines no root leads to.
    void dump(std::ostream &os) const;

    /**
     * @brief Schedule a coroutine for resumption
     *
     * Called by awaiters when their event fires. The coroutine
     * is added to the ready queue and will resume on next run_ready().
     *
     * Thread Safety: **must** be called from the thread
     * that owns this scheduler — typically the VirtualCore worker or the
     * I/O listener thread. Cross-thread wake-ups are NOT supported: a call
     * made on another thread is `offload(fn, args...)` (offload.h); any other
     * signal to a coroutine from a different thread goes through the mailbox.
     *
     * @param handle The coroutine handle to resume
     */
    QB_GNU_ALWAYS_INLINE void
    schedule_resume(std::coroutine_handle<> handle) {
        if (!handle || handle.done())
            return;
        if (!in_flight_.insert(handle.address()))
            return; // dedup: already queued
        ready_queue_.push_back(handle, *this);
    }

    /**
     * @brief Enqueue a handle at the end of the ready queue, once even if another wake got there first.
     *
     * Used by yield_awaiter to reschedule the current coroutine at the end of the
     * queue without allocating an intermediate coroutine.
     *
     * @param handle The coroutine handle to schedule
     */
    void
    enqueue_for_later(std::coroutine_handle<> handle) {
        schedule_resume(handle);
    }

    /// The place of the last entry of the ready queue, what a wait keeps when it queues its coroutine: the coroutine's own
    /// entry, or, when it was queued already, one behind it. Read only just after a coroutine was queued here.
    [[nodiscard]] std::uint32_t
    last_place() const noexcept {
        return ready_queue_.last_place();
    }

    /**
     * @brief The wait that queued `h` at `place` (`last_place()` then) is over and the coroutine goes on: it leaves the
     *        ready queue, unless the drain is what resumed it.
     * @details A drain pops an entry before it resumes it, so an entry still in the queue is that of a coroutine resumed
     *          by its handle: `forget()` takes it out, and no drain resumes the coroutine again for a wait it has left. In
     *          the usual order, two reads and a comparison: nothing is looked up.
     */
    void
    leave_queue(std::coroutine_handle<> h, std::uint32_t place) noexcept {
        if (ready_queue_.may_hold(place)) [[unlikely]]
            forget_apart(h, place);
    }

    /**
     * @brief Run ready coroutines
     *
     * Processes coroutines in the ready queue. If max_count is 0, drains the
     * queue; otherwise runs at most max_count coroutines (useful for tests that
     * expect "one step" semantics).
     * Only destroys handles that the scheduler owns (from spawn);
     * continuations own their inner frames and destroy them via the task.
     *
     * @param max_count Maximum number of coroutines to run; 0 = no limit
     * @return Number of coroutines executed
     */
    std::size_t
    run_ready(std::size_t max_count = 0) {
        // A drain NESTED in a drain resumes nothing and returns 0.
        // It is reached legitimately: library code that pumps the loop from a
        // coroutine body -- `Redis::await()`, `Transaction::await()` -- runs
        // `listener::run()`, and so this function, under the drain that resumed
        // that body. The coroutines such a pass makes ready stay queued, and the
        // enclosing drain resumes them once the running coroutine yields.
        // Proceeding instead would:
        //   1. Double-resume a handle that the outer frame already popped
        //      (since `in_flight_.erase` has already happened for it).
        //   2. Destroy handles while the outer frame still holds a local
        //      reference to them (`handle` on the stack).
        //   3. Break `max_count`-based fairness accounting.
        //
        // The flag is per scheduler rather than thread_local, so tests that
        // create several schedulers on one thread stay independent. Until 3.3
        // this branch asserted in a debug build, so a nested pass aborted there
        // and only release had the defined behaviour (Huly QB-253). The test
        // lives here and not in `listener::run()`, deliberately: that body is
        // inlined into `VirtualCore::__workflow__`, and a condition added to it
        // reshaped the whole hot loop (+3 % on the pure actor pass, measured).
        // The blocking pumps still refuse this context, earlier and loudly:
        // `run_sync`, `run_for` and `async::run` and its siblings go through
        // `ensure_not_inside_ready_drain()`, which asserts in debug and throws
        // `std::logic_error` -- `is_draining_ready()` is the query it asks.
        if (in_run_ready_) {
            return 0;
        }
        struct ReentrancyGuard {
            bool &flag;
            explicit ReentrancyGuard(bool &f) noexcept
                : flag(f) {
                flag = true;
            }
            ~ReentrancyGuard() noexcept {
                flag = false;
            }
        } guard{in_run_ready_};

        std::size_t count = 0;

        while (!ready_queue_.empty()) {
            ready_item item = ready_queue_.front();
            ready_queue_.pop_front();

            // Forgotten while queued (counted in `forgotten_`; its frame may be gone, or be another): skipped, unread.
            if (forgotten_.take(item.handle.address()) || in_flight_.erase(item.handle.address()) == 0) [[unlikely]]
                continue;
            std::coroutine_handle<> handle = item.handle;

            if (!handle.done()) {
                QB_SCHED_TRACE("run_ready resume handle=%p", (void *) handle.address());
                handle.resume();
                // Do NOT destroy completed frames here. A spawned coroutine
                // typically reaches final_suspend via SYMMETRIC TRANSFER from an
                // awaited inner task — its own handle is never re-examined by
                // this loop, so an inline destroy would miss it (frame leak).
                // Instead a detached frame defers its own destruction at
                // final_suspend (task<void>'s final awaiter) into the completed frames,
                // which are drained below. Continuation/owned-by-task<T> frames
                // are freed by their owning task object, never here.
                if (++count == max_count)
                    break;
            }
        }

        if (has_completed())
            drain_completed();
        return count;
    }

private:
    /// A completed frame waits here for its destruction.
    [[nodiscard]] bool
    has_completed() const noexcept {
        return completed_ != nullptr || !frames_to_destroy_.empty();
    }

    // Destroy the completed frames, the last one first and each once, with those that a destruction completes.
    // Out of line: inlined, it keeps a register or two from the loop that resumes.
    QB_NOINLINE void
    drain_completed() {
        do {
            while (completed_)
                destroy_last_completed();
            if (!frames_to_destroy_.empty()) [[unlikely]]
                destroy_one_completed();
        } while (has_completed());
    }

    QB_NOINLINE QB_COLD void
    destroy_one_completed() {
        if (completed_)
            return destroy_last_completed();
        auto const h = frames_to_destroy_.back();
        frames_to_destroy_.pop_back();
        destroy_completed_frame(h);
    }

    // It leaves the list before anything of it ends.
    QB_GNU_ALWAYS_INLINE void
    destroy_last_completed() {
        completed_frame &frame = *completed_;
        completed_             = frame.next_completed_;
        if (completed_)
            completed_->completed_in_ = &completed_;
        frame.borrower_ = nullptr; // its destructor reads it
        destroy_completed_frame(detail::handle_from_promise(frame));
    }

    // One another live scheduler owns -- it finished here -- leaves that owner's set too (Huly QB-1243).
    QB_GNU_ALWAYS_INLINE void
    destroy_completed_frame(std::coroutine_handle<> h) {
        if (owned_frames_.erase(h.address()) == 0) [[unlikely]]
            scrub_elsewhere(this, h);
        h.destroy();
    }

public:
    /**
     * @brief Check if there are ready coroutines
     * @return true if a coroutine is queued to resume (an entry forgotten while queued is none)
     */
    [[nodiscard]] bool
    has_ready() const {
        return !in_flight_.empty();
    }

    /**
     * @brief Anything a `run_ready()` turn would do: a coroutine to resume, or a completed
     *        spawned frame to free.
     * @details What `listener::has_work()` asks. The deferred-destroy list only drains at the
     *          end of a `run_ready()` turn; a frame that reaches final_suspend outside one -- a
     *          spawned coroutine completed by an `ask` reply resumed inline from the handler that
     *          routed it -- would otherwise wait for the next unrelated coroutine activity, or
     *          for the teardown, to be freed.
     */
    [[nodiscard]] bool
    has_work() const {
        return !in_flight_.empty() || has_completed();
    }

    /**
     * @brief Check whether this scheduler is currently draining ready coroutines.
     *
     * Used by sync bridge helpers (`run_sync`, `run_for`) to reject nested event-loop
     * pumping from inside a coroutine/body already executing under `run_ready()`.
     */
    [[nodiscard]] bool
    is_draining_ready() const noexcept {
        return in_run_ready_;
    }

    /**
     * @brief Get the number of pending coroutines.
     * @return The coroutines queued to resume, exact (O(1)): an entry forgotten while queued is not one.
     */
    [[nodiscard]] std::size_t
    pending_count() const noexcept {
        return in_flight_.size();
    }

    /**
     * @brief Get the current thread's scheduler
     * @return Reference to the thread-local scheduler
     *
     * When none is bound yet, binds the thread's `listener::current` scheduler (creating the
     * listener and its scheduler on a thread that has none) on the cold out-of-line path
     * `detail::bind_thread_scheduler()`, so whatever is queued here is drained by that loop.
     * There is no private fallback: a scheduler nobody pumps was the defect (Huly QB-271). Once the
     * thread's `listener::current` is destroyed there is nothing to bind: the request stops the
     * process on a line that names it (`detail::refuse_after_thread_loop()`, Huly QB-1246).
     */
    static CoroutineScheduler &
    current() {
        if (!current_) [[unlikely]]
            return detail::bind_thread_scheduler();
        return *current_;
    }

    /**
     * @brief Get pointer to current scheduler
     * @return Pointer to thread-local scheduler, or nullptr if not created
     */
    [[nodiscard]] static CoroutineScheduler *
    current_ptr() noexcept {
        return current_;
    }

    /**
     * @brief Set the current thread's scheduler
     * @param scheduler The scheduler to use
     *
     * Used by listener to set its internal scheduler as current.
     */
    static void
    set_current(CoroutineScheduler *scheduler) noexcept {
        current_ = scheduler;
    }

    /**
     * @brief Get the number of active coroutines tracked by this scheduler
     * @return Ready + suspended frames currently alive in this scheduler.
     *
     * Semantics:
     *   `active_count()` counts *ready* frames (pending in the ready queue,
     *   equivalent to `in_flight_.size()`) and *suspended* frames (parked
     *   on an awaiter). Previously it returned `in_flight_.size()
     *   + ready_queue_.size()`, which double-counts (every ready frame is
     *   in both containers) and silently excluded every coroutine sleeping
     *   on a watcher — defeating the purpose of the accessor for drain /
     *   shutdown loops.
     */
    [[nodiscard]] std::size_t
    active_count() const {
        return in_flight_.size() + suspended_coroutines_.size();
    }

    /**
     * @brief Register a coroutine as suspended (waiting on I/O/timer)
     *
     * Called by awaiters when they suspend a coroutine. The coroutine
     * will be tracked until it is resumed or the scheduler is destroyed.
     *
     * @param handle The coroutine handle that is now suspended
     */
    void
    register_suspended(std::coroutine_handle<> handle) {
        if (!handle)
            return;
        suspended_coroutines_.insert(handle.address());
        QB_SCHED_TRACE("register_suspended handle=%p total_suspended=%zu", (void *) handle.address(), suspended_coroutines_.size());
    }

    /**
     * @brief Unregister a suspended coroutine (it was resumed or cancelled)
     *
     * Called by awaiters when they resume a coroutine or when the operation
     * completes/cancels.
     *
     * @param handle The coroutine handle that is no longer suspended
     */
    void
    unregister_suspended(std::coroutine_handle<> handle) {
        if (!handle)
            return;
        suspended_coroutines_.erase(handle.address());
        QB_SCHED_TRACE("unregister_suspended handle=%p remaining_suspended=%zu", (void *) handle.address(), suspended_coroutines_.size());
    }

    /**
     * @brief Destroy every coroutine this scheduler OWNS -- each spawned root, and its chain down to the awaiter
     *        parked on a watcher, whose destructor stops it. A frame it does not own (a task driven by hand, never
     *        spawned) is left to its task<T>, which destroys it once (Huly QB-1220). The destructor and `recycle()`
     *        run it, in the orders they accept. A no-op in the others: while one of this scheduler's coroutines is
     *        executing (a drain, or qb-core resuming one inline), on another thread, after its thread's loop.
     */
    void
    destroy_all_suspended() {
        // Destroy spawned (owned) coroutine ROOTS first. A spawned coroutine that
        // awaits an inner task is parked as that inner frame's `continuation_`; it is
        // tracked only in `owned_frames_`, NOT in `suspended_coroutines_` (only the
        // innermost I/O/timer awaiter registers there). Destroying a root cascades
        // through `task<T>::~task` down its whole chain to the suspended leaf, whose
        // awaiter destructor stops the watcher AND calls unregister_suspended() — so
        // the leaf removes itself from `suspended_coroutines_` as the tree unwinds.
        // Without this pass the owned root frame is orphaned: its suspended leaf is
        // not its owner, and every intermediate spawned frame would leak with it
        // (the symptom: an abandoned coroutine_scope whose worker is parked on a
        // non-cancellable sleep when the scope is torn down — `cancel_all` cannot
        // wake a plain sleep(), so the worker tree is still parked at reset).
        //
        // Nothing owned and nothing parked -- every engine teardown after a clean run -- is nothing
        // to do: return before building the snapshot (`recycle()` runs this three times per `~VirtualCore`;
        // a clean run needs no table scan).
        if (owned_frames_.empty() && suspended_coroutines_.empty())
            return;
        // Never while one of its own coroutines is executing -- `exit()` in a coroutine body ends the thread's
        // listener from inside it -- and destroying that one would run its awaiters' destructors a second time.
        // Which root the executing frame belongs to is not known here (a drain resumes the leaf a waker queued,
        // never its root), so nothing is destroyed; the destructor then reports what is left. Nor on another
        // thread than its own, nor after its thread's loop: what these frames wait on cannot be reached from here.
        if (resuming_one_of_its_own() || !detail::built_on_this_thread(this) || detail::thread_loop_gone()) [[unlikely]]
            return;
        // SAFETY INVARIANT: empty owned_frames_ BEFORE the cascade. Destroying a root runs awaiter
        // destructors that may call cancel_spawned() on sibling frames; with owned_frames_ already
        // empty those calls hit the `owned_frames_.erase(addr)==0` gate and no-op, so the snapshot
        // loop below stays the single destroyer of each owned frame (no double-free). Swapping the
        // whole table takes that snapshot without allocating.
        detail::flat_ptr_set owned_roots;
        owned_roots.swap(owned_frames_);
        owned_roots.for_each([this](void *addr) {
            // A root at its final suspension may also wait among completed frames, here or in another scheduler: out of
            // there first, by the links it holds, so that no drain frees it a second time -- and FREED HERE like the
            // others, or nothing would. That window is not empty: an `ask` reply resumes its frame inline from the
            // handler that routed it (ask_awaiter::deliver_thunk), so a coroutine can reach its end inside a core pass,
            // and the actor it belongs to can die in that same pass.
            auto const handle = std::coroutine_handle<>::from_address(addr);
            leave_completed(handle);
            // A stale ready entry -- a root resumed by hand rather than by run_ready(), so never popped, or one a
            // waker queued in another live scheduler, current when it fired (Huly QB-1245) -- is forgotten before
            // its frame goes: the drain skips it unread instead of calling done() on freed memory.
            forget(handle);
            scrub_elsewhere(this, handle);
            QB_SCHED_TRACE("destroy_all_suspended destroying owned root handle=%p", (void *) addr);
            handle.destroy();
        });
        if (owned_frames_.empty()) {
            owned_roots.clear();
            owned_roots.swap(owned_frames_);
        }

        // A frame still registered as suspended after the cascade is NOT this scheduler's: the
        // root of its chain is a task<T> driven by hand -- never spawned -- and that task destroys
        // it. This pass used to destroy such a frame too, so the task destroyed it a second time
        // when it went out of scope (Huly QB-1220: a hand-driven `sleep()` or socket wait kept
        // across `listener::reset_coro_scheduler()`). It is dropped from the
        // bookkeeping instead (as is a destroyed root's own registration, if its awaiter left one),
        // unreported: the frame is its task's. Its awaiter reaches the scheduler it registered with
        // while that one lives, else the CURRENT one (`registration_scheduler()`), never one that is
        // gone -- and its watcher, still armed, resumes it through the scheduler current when it fires.
        // A chain that awaits a helper that spawns (a combinator, a scope, a timeout, make_cancellable, with_deadline,
        // make_shared_task) loses those frames here, never resumed by them; the helper keeps no handle to them (QB-1238).
        // A frame nobody owns any more (a handle `detach()`ed and dropped) is leaked by its dropper.
        QB_SCHED_TRACE("destroy_all_suspended drops %zu frame(s) it does not own", suspended_coroutines_.size());
        suspended_coroutines_.clear();
    }

    /**
     * @brief Queue a completed frame that nobody owns for destruction by the next drain.
     *
     * For a coroutine type of the program: the end of a spawned `task<void>` does not come here, it links its own frame
     * (`detail::defer_spawned_frame_destruction()`) and asks for no memory. The frame is suspended at its end (it cannot
     * destroy itself), so run_ready() destroys it: in the drain that destroys the spawned coroutines that ended, after
     * them, the last one queued first. Where the memory of a longer list is refused, the one that has waited longest is
     * destroyed now and leaves its place: nothing is thrown at the end of a coroutine, which could not take it.
     */
    void
    defer_destroy(std::coroutine_handle<> h) noexcept {
        if (!h)
            return;
        std::coroutine_handle<> gives_its_place;
        if (frames_to_destroy_.size() == frames_to_destroy_.capacity()) [[unlikely]] {
            try {
                frames_to_destroy_.reserve(2 * frames_to_destroy_.size());
            } catch (std::bad_alloc const &) {
                gives_its_place = frames_to_destroy_.front(); // the constructor made room for eight
                frames_to_destroy_.erase(frames_to_destroy_.begin());
            }
        }
        frames_to_destroy_.push_back(h);
        if (gives_its_place) [[unlikely]]
            destroy_completed_frame(gives_its_place);
    }

private:
    /// `forget()`, out of line: the end of a wait calls it for a coroutine resumed by its handle alone.
    QB_NOINLINE QB_COLD void
    forget_apart(std::coroutine_handle<> h, std::uint32_t place) noexcept {
        ready_queue_.settle();
        if (h && in_flight_.contains(h.address()) && ready_queue_.at_or_before(h, place))
            forget(h);
    }

    /// Room for one more spawned coroutine wherever `enter_spawned()` enters it, or an exception and nothing entered.
    /// Out of line: inlined, it keeps `enter_spawned()` itself from being.
    QB_NOINLINE void
    make_room_to_spawn(void *frame, std::coroutine_handle<> first) {
        owned_frames_.make_room(frame);
        if (in_flight_.contains(first.address()))
            return;
        in_flight_.make_room(first.address());
        ready_queue_.make_room(first, *this);
    }

    /// Takes the frame of @p t over and queues @p first: the frame itself, or the task it waits for (`spawn_called()`).
    std::coroutine_handle<> enter_spawned(task<void> &t, std::coroutine_handle<> first);

    friend void                    detail::spawn_called(CoroutineScheduler &scheduler, std::string_view name, task<void> &&owner);
    friend std::coroutine_handle<> detail::defer_spawned_frame_destruction(std::coroutine_handle<> handle) noexcept;

    using completed_frame = task<void>::promise_type;

    static completed_frame &
    completed_of(std::coroutine_handle<> h) noexcept {
        return detail::promise_of(task<void>::handle_type::from_address(h.address()));
    }

    /// The end of a spawned coroutine: its frame waits here for a drain, linked through its own promise.
    void
    enter_completed(completed_frame &frame) noexcept {
        if (completed_)
            completed_->completed_in_ = &frame.next_completed_;
        frame.next_completed_ = completed_;
        frame.completed_in_   = &completed_;
        frame.deferred_       = true;
        completed_            = &frame;
    }

    /// A completed frame leaves the list it waits in, this scheduler's or another's: O(1), nothing is searched. The two
    /// links read again as what they are the rest of the time, null. No-op for a frame that waits in none.
    static void
    leave_completed(completed_frame &frame) noexcept {
        if (!frame.deferred_)
            return;
        completed_frame *const next = frame.next_completed_;
        *frame.completed_in_        = next;
        if (next)
            next->completed_in_ = frame.completed_in_;
        frame.deferred_     = false;
        frame.continuation_ = nullptr;
        frame.borrower_     = nullptr;
    }

    static void
    leave_completed(std::coroutine_handle<> owned) noexcept {
        leave_completed(completed_of(owned));
    }

    /// The completed frames are let go, not destroyed: each may still have an owner, which must not find this list.
    void
    drop_completed() noexcept {
        while (completed_)
            leave_completed(*completed_);
        frames_to_destroy_.clear();
    }

    /// `detail::defer_spawned_frame_destruction()` with no scheduler bound here. Out of line, so that the end of a
    /// spawned coroutine is a leaf.
    QB_NOINLINE static std::coroutine_handle<>
    defer_spawned_apart(std::coroutine_handle<> handle) noexcept {
        if (!detail::thread_loop_gone()) // finished after the thread's loop: its owner keeps the frame, and counts it
            detail::bind_thread_scheduler().enter_completed(completed_of(handle));
        return std::noop_coroutine();
    }

    /**
     * @brief Wrapper coroutine that owns the callable in its frame.
     *
     * Since fn is a **value parameter**, C++ copies/moves it into the
     * coroutine state at construction — the callable stays alive for the
     * entire duration of the spawned coroutine regardless of the original
     * lambda's lifetime.
     */
    template <typename F>
    static task<void>
    invoke_owned_(F fn) {
        detail::called made{fn};
        co_await made;
        if constexpr (!decltype(made)::is_task) // called as an lvalue, `fn` may answer something else
            co_await made.answer();
    }

    struct ready_item {
        std::coroutine_handle<> handle;
        std::size_t             place;
    };

    /**
     * @brief The ready queue: a power-of-two ring buffer that grows and never shrinks.
     * @details A per-node MPSC queue was once replaced with `std::deque`, which amortises
     *          allocation on libstdc++/libc++ (512-byte blocks) — but MSVC's deque block is 16
     *          bytes, exactly one `ready_item`, so every `push_back` was a heap allocation and
     *          every `pop_front` a free, on every coroutine resume. A ring buffer allocates only
     *          when it doubles. Mono-thread access, no atomics, no mutex. Nothing is erased from
     *          the middle: an entry whose frame was forgotten while queued stays until a drain or a refused growth
     *          skips it. `pending_count()` reads the in-flight set.
     */
    class ready_ring {
    public:
        ready_ring()                              = default;
        ready_ring(const ready_ring &)            = delete;
        ready_ring &operator=(const ready_ring &) = delete;
        ~ready_ring() {
            ::operator delete[](buf_);
        }
        void
        prepare(std::size_t bound) {
            spare_.prepare(cap_, bound, 64);
            assert(cap_ >= bound || spare_.capacity >= bound);
        }
        [[nodiscard]] bool
        empty() const noexcept {
            return head_ == tail_;
        }
        [[nodiscard]] std::size_t
        tail() const noexcept {
            return tail_;
        }
        [[nodiscard]] bool
        before(std::size_t end) const noexcept {
            return !empty() && static_cast<std::ptrdiff_t>(front().place - end) < 0;
        }
        [[nodiscard]] const ready_item &
        front() const noexcept {
            return buf_[head_ & mask_];
        }
        void
        pop_front() noexcept {
            ++head_;
            ++floor_;
        }
        void
        use_reserve(CoroutineScheduler &scheduler) noexcept {
            if (has_room())
                return;
            if (spare_.capacity <= cap_) {
                // Forgotten entries may fill the ring even when all live
                // handles fit. Reclaim their places before the next push.
                compact(scheduler);
                return;
            }
            std::size_t n;
            auto       *next = spare_.take(n);
            install(next, n);
        }
        void
        push_back(std::coroutine_handle<> h, CoroutineScheduler &scheduler) {
            make_room(h, scheduler);
            put(h);
        }
        /// One more entry asks for no memory.
        [[nodiscard]] bool
        has_room() const noexcept {
            return tail_ - head_ != cap_;
        }
        void
        make_room(std::coroutine_handle<> h, CoroutineScheduler &scheduler) {
            if (!has_room())
                grow(scheduler, h);
        }
        void
        put(std::coroutine_handle<> h) noexcept {
            buf_[tail_ & mask_] = {h, tail_};
            ++tail_;
        }
        void
        clear() noexcept {
            head_ = tail_;
            settle();
        }
        /// An entry's place: how many were queued before it since the ring was built, its low 32 bits. The ring growing,
        /// turning or compacting does not change it.
        [[nodiscard]] std::uint32_t
        last_place() const noexcept {
            return static_cast<std::uint32_t>(tail() - 1);
        }
        /// False once the entry at `place` was taken: one comparison, for every wait asks as it ends. True for the others,
        /// and for some that were taken: those a compaction left below the first entry, until settle().
        [[nodiscard]] bool
        may_hold(std::uint32_t place) const noexcept {
            return static_cast<std::int32_t>(place - floor_) >= 0;
        }
        void
        settle() noexcept {
            floor_ = static_cast<std::uint32_t>(empty() ? tail_ : front().place);
        }
        // A hand resume can leave a wake behind. An earlier ticket cannot withdraw a newer wake at the same address.
        bool
        at_or_before(std::coroutine_handle<> h, std::uint32_t place) const noexcept {
            auto const &item = buf_[last_index(h)];
            return last_place() - place <= last_place() - static_cast<std::uint32_t>(item.place);
        }

        QB_NOINLINE void
        clear_last(std::coroutine_handle<> h) noexcept {
            buf_[last_index(h)].handle = {};
        }

    private:
        // Only the last entry at an address can be live. All earlier entries at that address are counted.
        std::size_t
        last_index(std::coroutine_handle<> h) const noexcept {
            auto n = tail();
            do {
                assert(n != head_);
                --n;
            } while (buf_[n & mask_].handle != h);
            return n & mask_;
        }

        // Take counts in FIFO order before packing towards the tail. Each copied item keeps its ticket,
        // so neither a saved place nor the end of the teardown snapshot moves.
        void
        compact(CoroutineScheduler &scheduler) noexcept {
            for (auto n = head_; n != tail(); ++n) {
                auto &item = buf_[n & mask_];
                if (scheduler.forgotten_.take(item.handle.address()))
                    item.handle = {};
            }
            auto out = tail();
            for (auto n = out; n != head_;) {
                auto const item = buf_[--n & mask_];
                if (item.handle)
                    buf_[--out & mask_] = item;
            }
            head_ = out;
        }

        /// Out of line: inlined, it keeps `push_back()` itself from being, which every wake runs.
        QB_NOINLINE void
        grow(CoroutineScheduler &scheduler, std::coroutine_handle<> h) {
            std::size_t ncap = cap_ ? cap_ * 2 : 64;
            ready_item *next;
            try {
                next = static_cast<ready_item *>(::operator new[](ncap * sizeof(ready_item)));
            } catch (std::bad_alloc const &) {
                compact(scheduler);
                if (has_room())
                    return;
                if (spare_.capacity < ncap) {
                    // A program may also queue a raw handle that never waited
                    // here. Undo its insertion if it has no reserved place.
                    scheduler.in_flight_.erase(h.address());
                    throw;
                }
                next = spare_.take(ncap);
            }
            install(next, ncap);
        }
        void
        install(ready_item *next, std::size_t ncap) noexcept {
            for (std::size_t n = head_; n != tail(); ++n)
                next[n & (ncap - 1)] = buf_[n & mask_];
            ::operator delete[](buf_);
            buf_  = next;
            cap_  = ncap;
            mask_ = ncap - 1;
        }
        ready_item                     *buf_   = nullptr;
        std::size_t                     cap_   = 0;
        std::size_t                     mask_  = 0;
        std::size_t                     head_  = 0; ///< Free-running, as `tail_`: the place of the next entry.
        std::size_t                     tail_  = 0;
        std::uint32_t                   floor_ = 0; ///< no entry has a lower place; `head_`, but after a compaction
        detail::wake_buffer<ready_item> spare_;
    };

    /**
     * @brief The ready-queue entries forgotten while queued, counted by the address they name: `forget()` adds one, a
     *        drain that pops one at a counted address takes it and skips the entry. Such an entry precedes every later
     *        entry at its address -- its frame was forgotten before another could be built there, the pool's next
     *        frame of that size above all -- so the first entries a drain pops at a counted address are the dead ones,
     *        and every coroutine resumes at the place of its own entry: the order of the wakes. Empty but after the
     *        reclaim of a woken frame, when a drain reads only its total. Open addressing, linear probing,
     *        backward-shift deletion; allocated at the first entry, doubled at half load, never shrunk. Mono-thread.
     */
    class forgotten_entries {
    public:
        forgotten_entries()                                     = default;
        forgotten_entries(const forgotten_entries &)            = delete;
        forgotten_entries &operator=(const forgotten_entries &) = delete;
        ~forgotten_entries() {
            ::operator delete[](_tab);
        }

        void
        clear() noexcept {
            if (_used)
                std::fill_n(_tab, capacity(), slot{});
            _used  = 0;
            _total = 0;
        }

        /// A refused growth leaves the old counts intact. The caller clears the slot instead.
        /// Include cleared slots in the total so an ordinary drain still needs only one test.
        /// Out of line: it runs only after a reclaim of a woken frame, and forget() stays as small as it was.
        QB_NOINLINE bool
        add(void *p) noexcept {
            ++_total;
            if ((std::size_t{_used} + 1) * 2 > capacity() && !grow())
                return false;
            std::size_t i = home(p);
            for (; _tab[i].key != nullptr; i = (i + 1) & (capacity() - 1)) {
                if (_tab[i].key == p) {
                    ++_tab[i].count;
                    return true;
                }
            }
            _tab[i] = {p, 1};
            ++_used;
            return true;
        }

        /// True, and one fewer counted, when an entry at `p` was forgotten: the entry a drain just popped is that one.
        QB_GNU_ALWAYS_INLINE bool
        take(void *p) noexcept {
            return _total != 0 && take_counted(p);
        }

    private:
        struct slot {
            void       *key;
            std::size_t count;
        };

        bool
        take_counted(void *p) noexcept {
            if (!p) {
                --_total;
                return true;
            }
            if (!_used)
                return false; // only cleared slots remain
            const std::size_t mask = capacity() - 1;
            std::size_t       i    = home(p);
            for (; _tab[i].key != p; i = (i + 1) & mask)
                if (_tab[i].key == nullptr)
                    return false;
            --_total;
            if (--_tab[i].count != 0)
                return true;
            for (std::size_t j = i;;) { // backward shift, as in detail::flat_ptr_set::erase()
                j = (j + 1) & mask;
                if (_tab[j].key == nullptr)
                    break;
                const std::size_t k = home(_tab[j].key);
                if (((i - k) & mask) < ((j - k) & mask)) {
                    _tab[i] = _tab[j];
                    i       = j;
                }
            }
            _tab[i] = {};
            --_used;
            return true;
        }

        [[nodiscard]] std::size_t
        home(void *p) const noexcept {
            const auto key = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)) >> 6; // as flat_ptr_set::home()
            return static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ull) >> _shift);
        }

        [[nodiscard]] std::size_t
        capacity() const noexcept {
            return _tab ? std::size_t{1} << (64 - _shift) : 0;
        }

        bool
        grow() noexcept {
            slot *const old     = _tab;
            const auto  old_cap = capacity();
            if (old_cap > UINT32_MAX || old_cap > ~std::size_t{} / (2 * sizeof(slot)))
                return false;
            const auto cap  = old_cap ? 2 * old_cap : 16;
            auto      *next = static_cast<slot *>(::operator new[](cap * sizeof(slot), std::nothrow));
            if (!next)
                return false;
            std::fill_n(next, cap, slot{});
            _tab   = next;
            _shift = old_cap ? _shift - 1 : 60;
            for (std::size_t n = 0; n < old_cap; ++n) {
                if (old[n].key == nullptr)
                    continue;
                std::size_t i = home(old[n].key);
                while (_tab[i].key != nullptr)
                    i = (i + 1) & (cap - 1);
                _tab[i] = old[n];
            }
            ::operator delete[](old);
            return true;
        }

        slot         *_tab   = nullptr;
        std::uint32_t _used  = 0; ///< addresses counted
        unsigned      _shift = 64;
        std::size_t   _total = 0; ///< entries counted or cleared
    };

    ready_ring ready_queue_;
    // The entries of `ready_queue_` forgotten while queued. A drain or compaction takes each one.
    forgotten_entries   forgotten_;
    CoroutineScheduler *next_ = nullptr; // every scheduler, including those beyond the lookup cache

    // The deduplication set. A turn that queues one coroutine need not hash its address twice:
    // keep the first address here, the others in the usual set. Refill the slot only from empty,
    // so an address still in the set cannot get in twice. Only live, non-null handles reach it.
    class ready_set {
        detail::wake_buffer<void *> spare_;
        void                       *first_ = nullptr;
        detail::flat_ptr_set        others_;

    public:
        [[nodiscard]] std::size_t
        size() const noexcept {
            return (first_ != nullptr) + others_.size();
        }
        [[nodiscard]] bool
        empty() const noexcept {
            return first_ == nullptr && others_.empty();
        }
        [[nodiscard]] bool
        contains(void *p) const noexcept {
            return first_ == p || others_.count(p);
        }
        void
        prepare(std::size_t bound) {
            others_.prepare(spare_, bound);
        }
        void
        use_reserve() noexcept {
            if (!empty())
                others_.use_reserve(spare_);
        }
        QB_GNU_ALWAYS_INLINE bool
        insert(void *p) {
            if (empty()) [[likely]] {
                first_ = p;
                return true;
            }
            return first_ != p && others_.insert(p, &spare_);
        }
        /// As in the set below: room for one more, made or refused, then an entry that asks for nothing.
        [[nodiscard]] bool
        has_room() const noexcept {
            return others_.has_room() || empty();
        }
        void
        make_room(void *p) {
            if (!empty() && first_ != p)
                others_.make_room(p, &spare_);
        }
        QB_GNU_ALWAYS_INLINE bool
        put(void *p) noexcept {
            if (empty()) [[likely]] {
                first_ = p;
                return true;
            }
            return first_ != p && others_.put(p);
        }
        QB_GNU_ALWAYS_INLINE bool
        erase(void *p) noexcept {
            if (first_ == p) {
                first_ = nullptr;
                return true;
            }
            return others_.erase(p) != 0;
        }
        void
        clear() noexcept {
            first_ = nullptr;
            others_.clear();
        }
    };
    ready_set in_flight_;

    // Frames the scheduler OWNS and must destroy when they complete (those
    // handed over by spawn(), which detaches the task<T>). This set is the authoritative
    // ownership record across suspensions.
    detail::flat_ptr_set owned_frames_;

    // Handles currently suspended (waiting on I/O or timers).
    // Accessed only from the VirtualCore thread — no mutex needed.
    detail::flat_ptr_set suspended_coroutines_;

    // The spawned frames that reached their final suspension and that the run_ready() drain has to destroy, the last one
    // first. A coroutine cannot destroy its own frame from there (it is suspended in it): it links it here, and its
    // promise holds the link to the next, so that no end of a coroutine asks for memory.
    completed_frame *completed_ = nullptr;

    // The same for coroutine types of the program, handed to defer_destroy().
    std::vector<std::coroutine_handle<>> frames_to_destroy_;

    // Re-entrancy guard for run_ready(). Set to true for the
    // duration of a `run_ready` call; the body of run_ready() checks this
    // up-front to refuse a nested invocation.
    bool in_run_ready_{false};

    // The callable of a coroutine this scheduler spawns is being called, by `detail::spawn_called()`: what is asked from
    // inside it -- a reset above all -- finds the scheduler busy, as from the coroutine's body.
    bool in_spawned_call_{false};

    // Thread-local current scheduler. `inline` + QB_ABI_ANCHOR, NOT a .cpp definition: an
    // out-of-line thread_local emits a `non-external` TLS descriptor, which gives a host and a
    // statically-linked plugin two "current schedulers" on one thread. See qb/utility/abi.h.
    QB_ABI_ANCHOR static inline thread_local CoroutineScheduler *current_ = nullptr;
};

// One live entry per admitted frame on each scheduler. The ring or its
// spare covers the bound, as does the half-full set or its own spare.
// A child embedded in its awaiting parent (HALO) borrows the same place.
// The parent waits for symmetric transfer while the child can be queued.
// Spawned runners escape to the scheduler and have independent lifetimes.
// Commit only after every scheduler can accept the additional frame.
inline void
detail::wake_budget::acquire() {
    if (bound >= (std::min) (std::size_t{UINT32_MAX} / 2, ~std::size_t{} / 32))
        throw std::bad_alloc{};
    if (!thread_loop().scheduler && !standby && !thread_loop_gone())
        prepare_thread_scheduler();
    for (auto *s = first; s; s = s->next_)
        s->prepare(bound + 1);
    ++bound;
}

// Global function for awaiters to get current scheduler
[[nodiscard]] inline CoroutineScheduler *
current_scheduler_ptr() noexcept {
    return CoroutineScheduler::current_ptr();
}

inline detail::running_scheduler::
operator CoroutineScheduler *() const noexcept {
    return CoroutineScheduler::current_ptr();
}
inline CoroutineScheduler *
detail::running_scheduler::operator->() const noexcept {
    return CoroutineScheduler::current_ptr();
}

namespace detail {
/// The slow half of a wake on a thread with no scheduler bound. Once the loop is gone the wake is dropped.
QB_NOINLINE QB_COLD inline CoroutineScheduler *
bind_for_wake() noexcept {
    return thread_loop_gone() ? nullptr : &bind_thread_scheduler();
}

inline CoroutineScheduler *
wake_scheduler() noexcept {
    if (auto *sched = CoroutineScheduler::current_ptr()) [[likely]]
        return sched;
    return bind_for_wake();
}
} // namespace detail

/**
 * @brief Schedule a coroutine via the current scheduler
 *
 * Helper function used by final_awaiter to schedule continuations, by
 * `shared_task`'s state flush, by channels / sync primitives / timers, etc.
 *
 * With no scheduler bound on this thread yet, it binds the loop's own first
 * (`detail::bind_thread_scheduler()`, the cold path `CoroutineScheduler::current()`
 * shares), so the handle is drained by `listener::current`. It used to assert in
 * debug and drop the handle in release: a waiter queued that way was never resumed
 * (Huly QB-271). Once the thread's `listener::current` is destroyed the
 * wake is DROPPED: nothing pumps that thread any more, and binding then built a scheduler
 * on the destroyed listener (a `channel` with static storage closed at exit, since 3.3.0;
 * Huly QB-1246).
 *
 * @param handle The coroutine handle to schedule
 */
inline void
schedule_via_current(std::coroutine_handle<> handle) noexcept {
    if (auto *sched = detail::wake_scheduler())
        sched->schedule_resume(handle);
}

/**
 * @brief A completion's wake, delivered from a reply handler (the qbm modules'): `handle` is queued on the current
 *        scheduler, the thread's being bound if none is, and dropped once the thread's loop is gone --
 *        `schedule_via_current()`'s rule, read on the same record.
 * @details Not `noexcept`: a raw handle that never took a place can still report refusal to the reply handler.
 */
inline void
resume_via_current(std::coroutine_handle<> handle) {
    auto *sched = CoroutineScheduler::current_ptr();
    if (!sched) [[unlikely]] {
        if (detail::thread_loop_gone())
            return; // delivered after the thread's loop: nothing will ever resume this frame
        sched = &detail::bind_thread_scheduler();
    }
    sched->schedule_resume(handle);
}

/**
 * @brief Enqueue a handle at the end of the current scheduler's ready queue
 *
 * Used by yield_awaiter to reschedule without allocating an intermediate coroutine.
 * A repeated wake keeps the original place.
 */
inline void
enqueue_for_later_via_current(std::coroutine_handle<> handle) noexcept {
    CoroutineScheduler::current().enqueue_for_later(handle);
}

/**
 * @brief Hand a completed detached (spawned) coroutine frame to the current
 *        scheduler for destruction. Declared in task.h and called from
 *        task<T>::final_suspend (which cannot deref the incomplete scheduler
 *        type itself). Defined here so the call resolves once scheduler.h is
 *        included (always the case via coroutine.h).
 */
inline void
defer_frame_destruction(std::coroutine_handle<> handle) noexcept {
    auto *sched = CoroutineScheduler::current_ptr();
    if (!sched) [[unlikely]] {
        if (detail::thread_loop_gone())
            return; // finished after the thread's loop: the frame stays with the scheduler that owns it, which counts it
        sched = &detail::bind_thread_scheduler();
    }
    sched->defer_destroy(handle);
}

namespace detail {
/// defer_frame_destruction() for a spawned task<void>, whose promise holds the links of the list it waits in: what lets
/// CoroutineScheduler::cancel_spawned() take it out without searching. Declared in task.h.
inline std::coroutine_handle<>
defer_spawned_frame_destruction(std::coroutine_handle<> handle) noexcept {
    auto *const sched = CoroutineScheduler::current_ptr();
    if (sched == nullptr) [[unlikely]]
        return CoroutineScheduler::defer_spawned_apart(handle);
    sched->enter_completed(CoroutineScheduler::completed_of(handle));
    return std::noop_coroutine();
}
} // namespace detail

namespace detail {
/**
 * @brief The thread's scheduler for a CLEANUP -- reclaiming a helper frame it owns, scrubbing a handle from its
 *        queues -- or null when there is nothing to clean: the thread's listener has no scheduler, or it is gone
 *        (it destroyed or abandoned every frame it owned).
 * @details What a destructor and a cancellation hook use instead of `coro_scheduler()`, which creates the scheduler
 *          and, once the thread's loop is gone, stops the process: a cleanup after the loop is dropped, never
 *          refused (Huly QB-1246). Read on the thread's record: no listener is reached, and none is built.
 */
[[nodiscard]] inline CoroutineScheduler *
cleanup_scheduler() noexcept {
    return thread_loop().scheduler;
}

/// CLEANUP: destroy a helper frame the thread's scheduler owns (`cancel_spawned()`); dropped after the loop.
inline void
cleanup_cancel_spawned(std::coroutine_handle<> handle) noexcept {
    if (CoroutineScheduler *const sched = cleanup_scheduler())
        sched->cancel_spawned(handle);
}

/// CLEANUP: scrub a frame its task is about to destroy from the thread's scheduler (`forget()`); dropped after the
/// loop (the task's destructor scrubs every live scheduler by itself).
inline void
cleanup_forget(std::coroutine_handle<> handle) noexcept {
    if (CoroutineScheduler *const sched = cleanup_scheduler())
        sched->forget(handle);
}
} // namespace detail

/*
 * forget_frame_if_current() -- declared in task.h -- is defined at the end of this file, beside the table of the
 * thread's live schedulers it scrubs (Huly QB-1245). It runs from task<T>::~task and move-assignment when a frame goes
 * before its end: a waker may already have queued that frame -- schedule_via_current() puts it in whichever scheduler
 * is current when the wake comes -- and the task can go while another scheduler is current, or none is (a temporary
 * listener that created its own scheduler leaves none bound when it goes). Until 3.4 only the current scheduler was
 * scrubbed, and since QB-1220 the one destroying its frames: a third live one kept the entry, and its next run_ready()
 * or teardown drain read the freed frame -- done() first, then a resume. The frame pool kept that read from
 * AddressSanitizer; qb-io-test-unit-scheduler-lifecycle counts the queues instead. Every scheduler that may hold the
 * frame now forgets it, including those beyond the lookup table's 16. The wake and resume paths are unchanged:
 * only a frame destroyed unfinished pays for it, as it always did; and since the scrub no longer depends on which
 * scheduler is current, a task may go anywhere on its thread.
 */

/**
 * @brief Implementation of CoroutineScheduler::spawn
 *
 * The coroutine is added to the ready queue and will be resumed
 * on the next run_ready() call. The task's handle is transferred
 * to the scheduler.
 */
inline std::coroutine_handle<>
CoroutineScheduler::spawn_tracked(task<void> &&t) {
    if (!t.handle())
        return {};
    return enter_spawned(t, t.handle());
}

QB_GNU_ALWAYS_INLINE std::coroutine_handle<>
CoroutineScheduler::enter_spawned(task<void> &t, std::coroutine_handle<> first) {
    const auto handle = t.handle();
    // All that can be refused comes first, while the task still owns its frame.
    void *const frame = handle.address();
    if (!owned_frames_.has_room() || !in_flight_.has_room() || !ready_queue_.has_room()) [[unlikely]]
        make_room_to_spawn(frame, first);
    owned_frames_.put(frame);
    if (in_flight_.put(first.address())) // else queued already: it keeps its place
        ready_queue_.put(first);
    // Nobody owns the frame from here: its end hands it to the scheduler current then.
    detail::promise_of(handle).spawned_ = true;
    (void) t.detach();
    QB_SCHED_TRACE("spawn handle=%p in_flight=%zu", (void *) handle.address(), in_flight_.size());
    return handle;
}

inline void
CoroutineScheduler::spawn(task<void> &&t) {
    spawn_tracked(std::move(t));
}

inline void
CoroutineScheduler::spawn(std::string_view name, task<void> &&t) {
    const auto handle = spawn_tracked(std::move(t));
    // the thread's table, erased by the frame's promise destructor; a name that cannot be stored (out of memory)
    // leaves the coroutine spawned and unnamed -- a name is a diagnostic, never a failed spawn
    if (handle && !name.empty())
        (void) detail::name_frame(handle.address(), name);
}

/**
 * @brief Spawns a coroutine that owns a callable, `owner`, the callable called before this returns (Huly QB-1306).
 * @details `owner` runs up to its `co_await` of a `called`. Refused an allocation anywhere, this throws `std::bad_alloc`:
 *          `owner`'s frame, the callable and what it made go once each, and @p scheduler is as it was. For the time of the call
 *          the scheduler is executing one of its own: the callable cannot reset it (Huly QB-1306).
 */
inline void
detail::spawn_called(CoroutineScheduler &scheduler, std::string_view name, task<void> &&owner) {
    const auto handle = owner.handle();
    const bool outer  = std::exchange(scheduler.in_spawned_call_, true);
    handle.resume(); // throws nothing: what the owner throws is kept for `await_resume()`
    scheduler.in_spawned_call_ = outer;
    if (handle.done()) [[unlikely]]
        return owner.await_resume(); // the callable was refused its memory: thrown here
    const auto first = std::exchange(promise_of(handle).continuation_, {});
    scheduler.enter_spawned(owner, first);
    if (!name.empty())
        (void) name_frame(handle.address(), name);
}

inline bool
CoroutineScheduler::set_suspension_tracking(bool on) {
    return detail::set_thread_tracking(on);
}

namespace detail {
// The schedulers alive on this thread. Trivially destructible on purpose: a scheduler destroyed at thread exit, after
// every thread_local object with a destructor, still finds it. A thread with more than 16 at once records the rest
// as unknown: an awaiter of theirs then falls back on the current scheduler. The table is the thread's own: a
// scheduler must be destroyed on the thread that built it (the mono-thread contract), or it stays known live there.
struct live_schedulers_t {
    CoroutineScheduler *slot[16];
    unsigned            count;
    bool                overflowed; ///< a scheduler built here found no slot: `built_on_this_thread()` cannot say no
};

QB_ABI_ANCHOR inline live_schedulers_t &
live_schedulers() noexcept {
    thread_local live_schedulers_t live{};
    return live;
}

// Leaving, a scheduler also unbinds itself if it is still the current one: a scheduler destroyed while current left
// the thread's current pointer dangling until its owner cleared it, and every "current" lookup followed it.
QB_ABI_ANCHOR inline void
track_live_scheduler(CoroutineScheduler *scheduler, bool alive) noexcept {
    live_schedulers_t &live = live_schedulers();
    if (!alive && CoroutineScheduler::current_ptr() == scheduler)
        CoroutineScheduler::set_current(nullptr);
    for (unsigned i = 0; i < live.count; ++i)
        if (live.slot[i] == scheduler) {
            if (!alive)
                live.slot[i] = live.slot[--live.count];
            return;
        }
    if (alive && live.count < std::size(live.slot))
        live.slot[live.count++] = scheduler;
    else if (alive)
        live.overflowed = true;
}

// One of `scheduler`'s coroutines is executing -- its drain is on the stack, or qb-core is resuming one inline: what
// the listener asks before it resets its scheduler.
inline bool
resuming_one_of_its_own(CoroutineScheduler const &scheduler) noexcept {
    return scheduler.resuming_one_of_its_own();
}

// Whether `scheduler` was built on the calling thread: it is in this thread's table from its constructor to the end
// of its destructor. A scheduler destroyed on another thread -- static storage, and `exit()` on a thread that is not
// its own -- is not, and its coroutines are that other thread's: their watchers are on its loop, which may be
// running. A thread that ever had more schedulers than slots answers yes for all of them (the table cannot tell).
QB_ABI_ANCHOR inline bool
built_on_this_thread(CoroutineScheduler const *scheduler) noexcept {
    live_schedulers_t const &live = live_schedulers();
    if (live.overflowed)
        return true;
    for (unsigned i = 0; i < live.count; ++i)
        if (live.slot[i] == scheduler)
            return true;
    return false;
}

QB_ABI_ANCHOR inline bool
is_live_scheduler(CoroutineScheduler const *scheduler) noexcept {
    live_schedulers_t const &live = live_schedulers();
    for (unsigned i = 0; i < live.count; ++i)
        if (live.slot[i] == scheduler)
            return true;
    return false;
}
} // namespace detail

/**
 * @brief The scheduler an awaiter that registered with `registered` at its suspension reaches when its wait ends (the
 *        unregistration at its resume or in its watcher's callback) and when it is destroyed (Huly QB-1220): `registered` while it lives -- the
 *        current one or not -- else the CURRENT scheduler. A task driven by hand, never spawned, can keep the frame
 *        across `listener::reset_coro_scheduler()`, which destroys `registered`; the cached pointer is then only
 *        compared, never followed. On the thread that pumps the loop the current scheduler is normally `registered`:
 *        one read. (A temporary listener that created its own scheduler leaves none bound until a lookup binds one.)
 */
[[nodiscard]] inline CoroutineScheduler *
registration_scheduler(CoroutineScheduler *registered) noexcept {
    CoroutineScheduler *const current = CoroutineScheduler::current_ptr();
    if (registered == current || registered == nullptr || !detail::is_live_scheduler(registered))
        return current;
    return registered;
}

/// Take a frame out of the suspended set of `registration_scheduler(registered)`. No-op without one.
inline void
unregister_suspended_from(CoroutineScheduler *registered, std::coroutine_handle<> handle) noexcept {
    if (auto *sched = registration_scheduler(registered))
        sched->unregister_suspended(handle);
}

/// The end of a wait, from its watcher: `unregister_suspended_from()`, then `schedule_via_current()`. On the thread that
/// pumps the loop both are the current scheduler's: one read of it. The scheduler the coroutine is queued on, or null once
/// the thread's loop is gone: the wake was dropped.
inline CoroutineScheduler *
wake_registered(CoroutineScheduler *registered, std::coroutine_handle<> handle) noexcept {
    if (CoroutineScheduler *const current = CoroutineScheduler::current_ptr(); current == registered && current != nullptr) [[likely]] {
        current->unregister_suspended(handle);
        current->schedule_resume(handle);
        return current;
    }
    if (registered != nullptr)
        unregister_suspended_from(registered, handle);
    schedule_via_current(handle); // the loop's scheduler, bound here if none is
    return CoroutineScheduler::current_ptr();
}

/// `CoroutineScheduler::leave_queue()` on `queued_on`, the scheduler a wait queued its coroutine on. No-op once that one is
/// gone: its queue went with it.
QB_NOINLINE QB_COLD inline void
leave_queue_elsewhere(CoroutineScheduler *queued_on, std::coroutine_handle<> handle, std::uint32_t place) noexcept {
    if (detail::is_live_scheduler(queued_on))
        queued_on->leave_queue(handle, place);
}
QB_GNU_ALWAYS_INLINE void
leave_queue_of(CoroutineScheduler *queued_on, std::coroutine_handle<> handle, std::uint32_t place) noexcept {
    if (queued_on == CoroutineScheduler::current_ptr()) [[likely]]
        queued_on->leave_queue(handle, place);
    else
        leave_queue_elsewhere(queued_on, handle, place);
}

namespace detail {
/// The place that the wake of a program's own coroutine needs, for a wait that takes its wake back itself:
/// awaiter_base, queued_wait and ask_awaiter know what they queued. The compiler drops the admission for qb's
/// promises, whose allocator has already paid for it.
struct foreign_place {
    bool counted = false;

    foreign_place()                                 = default;
    foreign_place(foreign_place const &)            = delete;
    foreign_place &operator=(foreign_place const &) = delete;

    template <typename Promise>
    [[nodiscard]] static constexpr bool
    needed() noexcept {
        return !requires { typename Promise::qb_frame_allocator; };
    }

    template <typename Promise>
    void
    prepare(std::coroutine_handle<Promise>) {
        if constexpr (needed<Promise>()) {
            if (!counted) {
                wake_budget::acquire();
                counted = true;
            }
        }
    }

    // A named awaiter can outlive a failed registration. Return the place
    // it just took if starting the operation throws.
    template <typename Promise, typename Start>
    void
    start(std::coroutine_handle<Promise> h, Start fn) {
        if constexpr (!needed<Promise>()) {
            fn(h);
        } else {
            bool const held = counted;
            prepare(h);
            try {
                fn(h);
            } catch (...) {
                if (!held) {
                    wake_budget::release();
                    counted = false;
                }
                throw;
            }
        }
    }

    /// The coroutine goes with its wake queued, or not: the wake leaves the queue, then the place is given back. Out of
    /// line, for a coroutine of qb never comes here.
    QB_NOINLINE QB_COLD void
    give_back(std::coroutine_handle<> h) noexcept {
        if (h)
            forget_frame_if_current(h);
        wake_budget::release();
        counted = false;
    }
};

/// The same, given back by its own destructor.
struct held_foreign_place : foreign_place {
    held_foreign_place() = default;
    held_foreign_place(held_foreign_place &&other) noexcept {
        counted = std::exchange(other.counted, false);
    }
    ~held_foreign_place() {
        if (counted) [[unlikely]]
            give_back({});
    }
};

/// The same place, for a wait whose record lies in a state it shares with what wakes it. This stays in the AWAITER, so
/// in the coroutine's frame: a coroutine destroyed with its wake queued takes the wake out of the queue before its place
/// is given back, however long the state lives on. A `task` does that for its own frame. The awaiter says resumed() first
/// thing in await_resume(): from there the coroutine may queue itself, and that wake is not the wait's to take.
struct foreign_wait {
    std::coroutine_handle<> handle{}; ///< set while a place is held

    foreign_wait() = default;
    foreign_wait(foreign_wait &&other) noexcept
        : handle(std::exchange(other.handle, {})) {}
    foreign_wait &
    operator=(foreign_wait &&other) noexcept {
        std::swap(handle, other.handle);
        return *this;
    }

    template <typename Promise>
    void
    prepare(std::coroutine_handle<Promise> h) {
        if constexpr (foreign_place::needed<Promise>()) {
            if (!handle)
                wake_budget::acquire();
            handle = h;
        }
    }

    /// The wait of @p h begins: @p begin starts it, whole or, where it throws, not at all, and the place goes back then --
    /// an awaiter with a name outlives the exception.
    template <typename Promise, typename Begin>
    void
    start(std::coroutine_handle<Promise> h, Begin begin) {
        if constexpr (!foreign_place::needed<Promise>()) {
            begin();
        } else {
            prepare(h);
            try {
                begin();
            } catch (...) {
                resumed();
                throw;
            }
        }
    }

    void
    resumed() noexcept {
        if (handle) [[unlikely]]
            give_back(false);
    }

    ~foreign_wait() {
        if (handle) [[unlikely]]
            give_back(true);
    }

private:
    /// Out of line, as foreign_place's: a coroutine of qb never comes here.
    QB_NOINLINE QB_COLD void
    give_back(bool still_waiting) noexcept {
        if (auto const h = std::exchange(handle, {}); still_waiting)
            forget_frame_if_current(h);
        wake_budget::release();
    }
};

/// A wait parked on a channel, a synchronization primitive or a token. The waiter owns this record.
/// Its wake queues the handle alone and keeps the place it took, as awaiter_base does. A scheduler
/// that went away before the wait ended is only compared (leave_queue_of).
struct queued_wait {
    std::coroutine_handle<> handle{};
    CoroutineScheduler     *scheduler = nullptr;
    std::uint32_t           place     = 0;
    foreign_place           foreign{};

    ~queued_wait() {
        if (foreign.counted) [[unlikely]]
            foreign.give_back(handle);
    }

    /// The wait of @p h begins: @p park registers it, whole or, where it throws, not at all, and the place goes back then. No
    /// handle is left either: with one, the destructor of a lock's awaiter, or of an event's, gives back what it was granted.
    template <typename Promise, typename Park>
    QB_GNU_ALWAYS_INLINE void
    start(std::coroutine_handle<Promise> h, Park park) {
        foreign.start(h, [&](std::coroutine_handle<>) {
            handle = h; // first: `park` may wake it
            try {
                park();
            } catch (...) {
                handle = {};
                throw;
            }
        });
    }

    QB_GNU_ALWAYS_INLINE void
    wake() noexcept {
        if (auto *current = wake_scheduler()) {
            current->schedule_resume(handle);
            scheduler = current;
            place     = current->last_place();
        }
    }

    // A zero timeout has already queued one turn. A hand-off or close in that turn can still
    // decide the result, even while another scheduler is current.
    QB_GNU_ALWAYS_INLINE void
    wake_channel() noexcept {
        if (scheduler) [[unlikely]]
            return wake_again();
        wake();
    }

    // The same scheduler deduplicates. On a change, retire the first turn as well.
    QB_NOINLINE QB_COLD void
    wake_again() noexcept {
        auto *const previous = scheduler;
        auto const  at       = place;
        wake();
        if (previous != scheduler)
            leave_queue_elsewhere(previous, handle, at);
    }

    QB_GNU_ALWAYS_INLINE void
    yield() noexcept {
        scheduler = &CoroutineScheduler::current();
        scheduler->enqueue_for_later(handle);
        place = scheduler->last_place();
    }

    // At await_resume, before handing over a value or throwing. Clearing the handle also tells a
    // lock or event destructor that the grant was consumed. Nothing to do for an immediate wait.
    QB_GNU_ALWAYS_INLINE void
    leave() noexcept {
        if (scheduler) {
            leave_queue_of(scheduler, handle, place);
            handle = {};
        }
    }
};
} // namespace detail

/// Scrub a frame from every set of `registration_scheduler(registered)` (`forget()`), before it is freed. No-op without one.
inline void
forget_frame_from(CoroutineScheduler *registered, std::coroutine_handle<> handle) noexcept {
    if (auto *sched = registration_scheduler(registered))
        sched->forget(handle);
}

namespace detail {
/**
 * @brief The body of forget_frame_if_current(), below, kept out of line (Huly QB-1245): every ~task and every async
 *        generator's destructor holds a call to it, run only for a frame destroyed unfinished, and inlined, its table
 *        walk slowed paths that never run it. The attribute sits on the helper alone:
 *        g++ refuses `noinline` on a function an earlier declaration made `inline` (`-Wattributes`, an error under
 *        `-Werror`), and forget_frame_if_current() must stay declared `inline` in task.h.
 */
QB_NOINLINE inline void
forget_frame_on_every_scheduler(std::coroutine_handle<> handle) noexcept {
    for (auto *s = wake_budget::first; s; s = s->next_)
        s->forget(handle);
}
} // namespace detail

/**
 * @brief Scrub a coroutine handle from every scheduler of this thread before its frame is freed: the current one, every
 *        other live one, and the one destroying its frames (Huly QB-1220, QB-1245). Declared in task.h, called from
 *        task<T>::~task / move-assignment for a still-in-flight frame: `forget()` takes it out of the in-flight and
 *        suspended sets and counts its ready-queue entry, so a waker that already queued it -- in whichever scheduler --
 *        cannot leave a handle for a later run_ready() or teardown drain (a use-after-free). A thread usually has one
 *        scheduler: one forget(), as before. The body runs out of line, in detail::forget_frame_on_every_scheduler().
 */
inline void
forget_frame_if_current(std::coroutine_handle<> handle) noexcept {
    detail::forget_frame_on_every_scheduler(handle);
}

namespace detail {
/**
 * @brief The shared state of a helper that spawns frames the scheduler owns, as each of those frames holds it: its
 *        parameter, so it lives exactly as long as the frame, whether the frame ever ran or not (Huly QB-1238).
 * @details The helpers -- `when_all` and `when_any` (their branches), a timeout (its runner), `make_cancellable()`
 *          (its runner), `with_deadline()` (its timer), a scope's timed join (its
 *          timer) -- keep each frame's handle in their state, `slot`, to reclaim it with `cancel_spawned()` when the
 *          awaiting coroutine goes first; a frame that completed cleared the slot, or a completion flag of the
 *          state kept the teardown from using it. A frame destroyed before it completed -- by
 *          `reset_coro_scheduler()`, `recycle_coro_scheduler()`, a `VirtualCore`'s end, before it ever ran or parked
 *          mid-way -- left its handle behind, and the helper's teardown, later, reclaimed whatever frame the
 *          frame pool had placed at that address since: a frame of an unrelated coroutine, of the next scheduler.
 *          Destroying this parameter clears the slot. A moved-from one (the ramp's own parameter, once the frame
 *          took its copy) clears nothing.
 */
template <typename State>
class spawned_state {
public:
    spawned_state(std::shared_ptr<State> state, std::coroutine_handle<> &slot) noexcept
        : state_(std::move(state))
        , slot_(&slot) {}
    spawned_state(spawned_state &&other) noexcept
        : state_(std::move(other.state_))
        , slot_(other.slot_) {}
    spawned_state(spawned_state const &)            = delete;
    spawned_state &operator=(spawned_state const &) = delete;
    spawned_state &operator=(spawned_state &&)      = delete;

    ~spawned_state() {
        if (state_)
            *slot_ = {};
    }

    [[nodiscard]] State *
    operator->() const noexcept {
        return state_.get();
    }

    [[nodiscard]] State &
    operator*() const noexcept {
        return *state_;
    }

    [[nodiscard]] explicit
    operator bool() const noexcept {
        return state_ != nullptr;
    }

private:
    std::shared_ptr<State>   state_;
    std::coroutine_handle<> *slot_;
};

/// Spawns the frames of such a helper, their handles kept in @p slots: all of them or, where one is refused its memory,
/// none (Huly QB-1306). None has run, the loop starts them: the tasks they were to await are as they were.
template <typename Slots, typename Spawn>
void
spawn_all_or_none(Slots &slots, Spawn spawn) {
    try {
        spawn();
    } catch (...) {
        for (auto &slot : slots)
            if (slot)
                cleanup_cancel_spawned(std::exchange(slot, {})); // the thread's scheduler has them, current or not
        throw;
    }
}
} // namespace detail
inline bool
CoroutineScheduler::alone_on_its_thread() const noexcept {
    detail::live_schedulers_t const &live = detail::live_schedulers();
    return live.count == 1 && live.slot[0] == this && current_ptr() == this && !live.overflowed;
}

/**
 * Every other scheduler of the thread that may hold `h` forgets it: each drops it from its queues and sets (Huly
 * QB-1245) and from its ownership set (Huly QB-1243) -- a root completes where it was resumed, and waits for its
 * destruction in the scheduler current then, so that one frees a frame another owns. The list it waits in is no other's
 * business: the frame holds its own links.
 */
QB_NOINLINE inline void // out of line: run_ready()'s drain calls it on its foreign path only
CoroutineScheduler::scrub_elsewhere(CoroutineScheduler const *self, std::coroutine_handle<> h) noexcept {
    for (auto *other = detail::wake_budget::first; other; other = other->next_) {
        if (other == self)
            continue;
        other->forget(h);
        other->owned_frames_.erase(h.address());
    }
}

} // namespace qb::io::async

#endif // QB_IO_ASYNC_COROUTINE_SCHEDULER_H
