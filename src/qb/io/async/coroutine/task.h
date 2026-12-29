/**
 * @file qb/io/async/coroutine/task.h
 * @brief C++20 coroutine task type for QB async I/O
 *
 * This file defines the task<T> class template, the primary coroutine type
 * for the QB framework. It integrates with libev for suspend/resume operations
 * and provides zero-cost abstraction in optimized builds.
 *
 * CRITICAL IMPLEMENTATION NOTES:
 * ==============================
 *
 * 1. VARIANT INITIALIZATION (CRITICAL BUG PREVENTION):
 *    The promise_type's result_ variant MUST be explicitly initialized to
 *    std::monostate (index 0). Without explicit initialization, the variant
 *    may contain a default-constructed T instead, causing await_ready() to
 *    return true prematurely and await_resume() to return uninitialized values.
 *
 *    REQUIRED: promise_type() : result_(std::in_place_index<0>) {}
 *
 * 2. LAMBDA COROUTINE CAPTURES (DANGLING REFERENCE PREVENTION):
 *    When creating coroutines from lambdas, temporary lambda objects create
 *    dangling references after the first suspension point.
 *
 *    UNSAFE - Temporary lambda:
 *    @code
 *    auto t = [&data]() -> task<void> {
 *        co_await sleep(100ms);
 *        use(data);  // DANGLING! Lambda destroyed before resume
 *    }();
 *    @endcode
 *
 *    SAFE - Store lambda in variable:
 *    @code
 *    auto coro_fn = [&data]() -> task<void> {
 *        co_await sleep(100ms);
 *        use(data);
 *    };
 *    auto t = coro_fn();  // keep coro_fn until t has ended
 *    @endcode
 *
 *    BEST - Use regular functions or capture by pointer:
 *    @code
 *    task<void> process_data(Data* data) {
 *        co_await sleep(100ms);
 *        use(*data);
 *    }
 *    @endcode
 *
 * 3. SYMMETRIC TRANSFER:
 *    This implementation uses symmetric transfer (returning coroutine_handle
 *    from await_suspend and final_suspend) to prevent stack overflow in deep
 *    coroutine chains. The compiler handles the transfer without recursion.
 *
 * 4. MOVE SEMANTICS:
 *    task<T> is move-only. The handle is transferred on move, and the moved-from
 *    task becomes empty. Always use std::move when passing tasks to spawn() or
 *    other functions.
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

#ifndef QB_IO_ASYNC_COROUTINE_TASK_H
#define QB_IO_ASYNC_COROUTINE_TASK_H

#include <memory>
#include <array>
#include <atomic>
#include <cassert>
#include <coroutine>
#include "promise_access.h" // handle_from_promise / promise_of: right for an over-aligned promise on clang-cl (QB-200)
#include "tracking.h"       // opt-in suspension tracking (QB-71)
#include <cstddef>
#include <cstdint> // std::uintptr_t -- CoroutineFrameAllocator::allocate_realigned
#include <cstdlib>
#include <exception>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <variant>
#include <qb/utility/prefix.h> // QB_LOCKFREE_CACHELINE_BYTES (canonical cache-line size)

// Debug trace macro (defined early for use in promise_type)
#ifdef QB_DEBUG_COROUTINES
#include <iostream>
#define QB_CORO_TRACE(id, stage) std::cerr << "[CORO] " << id << ": " << stage << "\n"
#else
#define QB_CORO_TRACE(id, stage) ((void) 0)
#endif

namespace qb::io::async {

// Forward declaration
class CoroutineScheduler;

namespace detail {
/// What `task<void>::promise_type::scheduler_` is since the promise keeps no scheduler: it reads as the pointer it was, to
/// the calling thread's current scheduler, null with none -- the one a coroutine that runs is resumed by. Defined in scheduler.h.
struct running_scheduler {
    inline                     operator CoroutineScheduler *() const noexcept;
    inline CoroutineScheduler *operator->() const noexcept;
};
} // namespace detail

// Defined in scheduler.h. Called from task<T>::final_suspend to hand a completed
// DETACHED (spawned) coroutine frame to the current scheduler for destruction:
// final_suspend cannot destroy its own frame (it is suspended in it), and a
// spawned frame has no continuation/owner to free it otherwise.
// `inline` is LOAD-BEARING, not decoration: scheduler.h defines this `inline`, so the only
// definition in the program is the one that TU emits. A non-inline first declaration makes every
// TU that sees task.h WITHOUT scheduler.h (i.e. entering through <qb/io.h>, or through this
// header directly) emit an undefined reference no archive can satisfy — and it silences the
// -Wundefined-inline that would otherwise say so. Do not drop it. See check-installed-headers.sh.
inline void defer_frame_destruction(std::coroutine_handle<>) noexcept;

// Defined in scheduler.h. Scrubs a coroutine handle from the current scheduler's ready /
// in-flight / suspended bookkeeping. Called from task<T>::~task (and move-assignment) just
// before destroying a still-in-flight frame: a waker may have already queued it via
// schedule_via_current() (e.g. a when_any/race loser subtree reclaimed in the same drain, or
// any wait-list awaiter — mutex/semaphore/channel/scope/...), so without this the freed frame
// would dangle in the ready queue for run_ready() to resume → heap-use-after-free. Mirrors the
// libev awaiter_base::unschedule() teardown for the parked-handle (wait-list) awaiters, applied
// centrally at every depth. CoroutineScheduler is incomplete here, hence the free-function hop.
// `inline` is LOAD-BEARING — see defer_frame_destruction above. This one is called from
// task<T>::~task, i.e. from destroying ANY task, so without it <qb/io.h> alone cannot link a
// program that owns a task<T>.
inline void forget_frame_if_current(std::coroutine_handle<>) noexcept;

// Defined OUT OF LINE in qb/io/logger.cpp, next to the `qb::io::cerr` it reports through — the
// same placement, and for the same reason, as `qb::detail::report_unhandled_coroutine_exception`
// in Actor.cpp: one policy, one place, and no I/O machinery pulled into this header. Deliberately
// NOT `inline` (contrast the two declarations above, whose definitions live in scheduler.h): this
// one has a real definition in the archive every qb-io consumer already links for `qb::io::cerr`.
//
// Called from task<T>::final_suspend on the DETACHED path only, and only when the promise
// actually holds one: the awaiter reads the promise's `failed_`, and touches no exception_ptr on
// the no-exception path (every ordinary completion).
// Called from task<T>::final_suspend on the DETACHED path only — no continuation and no `task<T>`
// owner — which is the exact state in which a stored exception can never be observed. Nothing
// awaits the frame, so `await_resume()` (the only place that rethrows) never runs and the
// exception dies with the promise. `Actor::spawn` / `spawn_detached` already report through
// `qb::detail::report_unhandled_coroutine_exception` because their wrapper coroutines CATCH
// (VirtualCore.h:1729-1738, 1753-1763) and therefore leave the wrapper promise clean — so they do
// not reach here and cannot double-report. The free-function path,
// `qb::io::async::coro_scheduler().spawn(t)`, has no such wrapper, and is what this covers.
void report_detached_coroutine_exception(std::exception_ptr ep) noexcept;

/// Why a `CoroutineScheduler` being destroyed left the coroutines it owns undestroyed: the orders in which
/// destroying them would run code that cannot run. See `~CoroutineScheduler`.
enum class coroutine_abandon_reason : unsigned char {
    loop_gone,      ///< destroyed after its thread's `listener::current`: the loop its coroutines waited on is gone
    draining,       ///< destroyed from inside one of its own coroutines (`exit()` in a coroutine body): one is executing
    foreign_thread, ///< destroyed on another thread than the one that built it: its coroutines wait on that thread's loop
    respawning,     ///< its coroutines' destructors kept spawning on it, teardown pass after teardown pass
};

// Defined OUT OF LINE in qb/io/logger.cpp too, for the same reasons. Called from
// `~CoroutineScheduler` when it leaves `count` coroutines it OWNS undestroyed -- the spawned roots,
// each with its chain -- for the reason `why` names. A scheduler destroys what it owns; these are
// the orders in which it cannot (until 3.4 it abandoned them in every order, Huly QB-1246).
// It adds `count` to the process-wide tally below and prints ONE line on `stderr` (`fputs`), in every
// build (Huly QB-84: until 3.2 a `fprintf` behind `#ifndef NDEBUG`). Reaching it is a lifecycle
// misuse -- destroy a scheduler before its thread's listener, on its own thread, and not from one
// of its own coroutines -- so it is never on a hot path.
void report_abandoned_coroutine_frames(std::size_t count, void const *scheduler, coroutine_abandon_reason why) noexcept;

/// The number of coroutines a scheduler owned and could not destroy when it was destroyed, since the
/// process started, every thread included: what an operator or a test reads to know a lifecycle went
/// wrong somewhere, since the frames themselves are unreachable (Huly QB-84). A coroutine, not a frame:
/// a root is counted once, whatever chain it awaits, and a frame a task driven by hand owns is never counted.
[[nodiscard]] std::size_t abandoned_coroutine_frames_total() noexcept;

// ============================================================================
// Coroutine frame freelist allocator
// ============================================================================
//
// Coroutine frames are churned at very high rate on the hot path
// (spawn → await → complete → free). Because the framework is strictly
// mono-thread per worker, a *thread-local* size-bucketed freelist can serve
// the vast majority of new/delete pairs without any lock or atomic, and
// without going through the global allocator.
//
// Design:
//   * Bucket size = ceil(frame_size / kAlign). kAlign = QB_LOCKFREE_CACHELINE_BYTES
//     (64 B on all current targets) so a pooled block is always cache-line aligned —
//     a coroutine frame may embed a cache-line-aligned qb::Event by value, and an
//     AVX target (-march=native, x86-64-v3) emits aligned moves for it.
//   * kMaxBucket buckets → frames up to kAlign * kMaxBucket (= 4 KiB with a 64 B
//     line) are pooled; larger frames fall through to ::operator new (these are rare
//     — they'd correspond to coroutines that hold a large by-value state, which is
//     discouraged anyway).
//   * Freed blocks are intrusively linked via their first 8 B, LIFO.
//   * Thread-exit draining: the free-list lives in a thread_local RAII holder
//     (BucketPool) whose destructor walks every bucket and ::operator delete's
//     each parked block. Without it, a spawned VirtualCore worker thread would
//     leak its entire frame pool on exit — the thread_local head pointers are
//     destroyed at thread teardown, orphaning the heap blocks they referenced
//     (visible as ROOT LEAKs under `leaks --atExit` from a worker thread; on the
//     main thread the pool is reachable until process exit and was never flagged).
//     At thread exit `live_frames` is 0 (all frames already deallocated back into
//     the pool), so the holder only ever frees idle, balanced pool memory.
//
// The allocator serves the promise types of `task<T>` and `async_generator<T>` (operator new/delete).
// Both sized and unsized delete are provided as CLASS members, which is always legal.
// The GLOBAL sized overloads are NOT: libstdc++ declares ::operator delete(void*, size_t
// [, align_val_t]) only under __cpp_sized_deallocation, and clang leaves that off (<= 18).
namespace detail {

// Every system block can supply one queued frame on each scheduler. A bucket hit
// reuses that place. A foreign wait borrows one until its awaiter goes away.
struct foreign_place;
struct wake_budget {
    QB_ABI_ANCHOR static inline thread_local std::size_t         bound   = 0;
    QB_ABI_ANCHOR static inline thread_local CoroutineScheduler *first   = nullptr;
    QB_ABI_ANCHOR static inline thread_local CoroutineScheduler *standby = nullptr;

    static inline void acquire();
    // A frame may end on another thread than the one that made it: that thread's pool keeps the block, and its place
    // stays counted where it was taken. The thread that ends it may have counted none.
    static void
    release() noexcept {
        if (bound != 0)
            --bound;
    }
};

class CoroutineFrameAllocator {
public:
    // Cache line: a frame may hold a qb::Event (QB_LOCKFREE_CACHELINE_ALIGNMENT) in its promise or across a suspension,
    // and C++20 does not align a frame for it: GCC, clang and clang-cl lay the frame out from the address this
    // operator new returns (MSVC realigns it), and ::operator new guarantees 16 B -- the Event at 16, 32 or 48 mod 64,
    // UB and a SIGSEGV wherever aligned vector moves are emitted. task<T> and async_generator<T> rely on these blocks up to
    // kAlign and on allocate_realigned past it, generator<T> on allocate_realigned. Use the canonical cache-line constant
    // (overridable via KNOWN_L1_CACHE_LINE_SIZE) rather than a magic 64 so the pool
    // always tracks the platform's true line size / the alignment Events are built with.
    static constexpr std::size_t kAlign     = QB_LOCKFREE_CACHELINE_BYTES;
    static constexpr std::size_t kMaxBucket = 64; // frames up to kAlign * kMaxBucket are pooled
    static_assert(kAlign >= alignof(std::max_align_t), "coroutine frame pool alignment must cover the platform's max scalar alignment");

    // Per-thread count of coroutine frames allocated through this pool and not
    // yet freed. Cheap diagnostic (thread_local — coroutines are mono-thread per
    // VirtualCore, so no cross-core contention). Tests assert it returns to its
    // baseline after coroutines complete, guarding against frame leaks.
    QB_ABI_ANCHOR static inline thread_local long live_frames = 0;

    /// The common pool hit stays in the coroutine ramp; empty buckets and oversized frames take allocate_slow.
    [[nodiscard]] static void *
    allocate(std::size_t size) {
        ++live_frames;
        const std::size_t idx = bucket_index(size);
        if (idx != 0 && idx <= kMaxBucket) {
            // pool() lazily constructs the thread_local BucketPool on first use,
            // which sets pool_alive(). allocate() is only ever called from a running
            // coroutine (never from a destructor during thread teardown), so the pool
            // is always in its alive window here.
            auto &head = pool().heads[idx - 1];
            if (head) {
                void *p = head;
                head    = *static_cast<void **>(p);
                return p;
            }
        }
        return allocate_slow(size);
    }

    static void
    deallocate(void *p, std::size_t size) noexcept {
        if (!p)
            return;
        --live_frames;
        const std::size_t idx = bucket_index(size);
        // Oversized frames, and the rare frame freed after this thread's pool was
        // already torn down (thread_local destruction order), go straight back to
        // the global allocator. Pushing onto a destroyed free-list would corrupt
        // freed memory / re-leak the block. allocate() mirrors this for `idx`, so
        // the size matches the aligned ::operator new used on the fallback path.
        if (idx == 0 || idx > kMaxBucket || !pool_alive()) {
            wake_budget::release();
            ::operator delete(p, std::align_val_t{kAlign});
            return;
        }
        auto &head               = pool().heads[idx - 1];
        *static_cast<void **>(p) = head;
        head                     = p;
    }

    /// Keep empty-bucket and oversized allocation out of the coroutine ramp. Tracking is owned by the awaiters.
    [[nodiscard]] static QB_NOINLINE void *
    allocate_slow(std::size_t size) {
        const std::size_t idx   = bucket_index(size);
        void             *block = nullptr;
        try {
            block = ::operator new(idx == 0 || idx > kMaxBucket ? size : idx * kAlign, std::align_val_t{kAlign});
            wake_budget::acquire();
            return block;
        } catch (...) {
            --live_frames;
            ::operator delete(block, std::align_val_t{kAlign});
            throw;
        }
    }

    // Only asynchronous promises need a place. A synchronous generator can
    // move to another thread and never enters a scheduler.
    [[nodiscard]] static QB_NOINLINE void *
    allocate_aligned_promise(std::size_t size, std::size_t alignment) {
        auto *frame = allocate_realigned(size, alignment);
        try {
            wake_budget::acquire();
        } catch (...) {
            deallocate_realigned(frame);
            throw;
        }
        ++live_frames;
        return frame;
    }

    /// A frame aligned to `alignment` (a power of two) where the pool cannot place it: generator<T>'s, a value that may
    /// die on another thread, and a pooled promise type's aligned past kAlign. An ordinary ::operator new block
    /// `alignment` bytes larger, the frame at its first aligned address past the word that keeps the block's own --
    /// MSVC's _aligned_malloc does the same, and glibc's aligned ::operator new is off its fast path (Huly QB-1246).
    /// Counts nothing in live_frames.
    [[nodiscard]] static void *
    allocate_realigned(std::size_t size, std::size_t alignment) {
        if (size > ~std::size_t{} - alignment)
            throw std::bad_alloc{};
        auto *const block = static_cast<char *>(::operator new(size + alignment));
        auto *const frame = block + (alignment - (reinterpret_cast<std::uintptr_t>(block) & (alignment - 1)));
        // block is at least 8-aligned, so the step is 8 to `alignment` bytes: room for the word below the frame
        reinterpret_cast<void **>(frame)[-1] = block; // what deallocate_realigned frees
        return frame;
    }

    static void
    deallocate_realigned(void *frame) noexcept {
        ::operator delete(static_cast<void **>(frame)[-1]);
    }

private:
    static std::size_t
    bucket_index(std::size_t size) noexcept {
        // Guarantee that each slot can store the intrusive `void*` that we
        // overlay when free.
        if (size < sizeof(void *))
            size = sizeof(void *);
        return (size + kAlign - 1) / kAlign;
    }

    // kMaxBucket slots — each slot is a LIFO head pointer for its size class.
    using BucketArray = std::array<void *, kMaxBucket>;

    // True while this thread's BucketPool is constructed and not yet destroyed.
    // allocate()/deallocate() consult it so a frame freed during thread_local
    // teardown (after ~BucketPool already ran) bypasses the dead free-list and
    // is returned straight to the global allocator instead of corrupting it.
    //
    // MUST stay a SEPARATE function-local thread_local (not a BucketPool member):
    // its trivially-destructible bool is constructed first (BucketPool's ctor sets
    // it) and so outlives ~BucketPool, which is exactly what lets a post-teardown
    // deallocate() read a valid `false`. Folding it into BucketPool would reintroduce
    // the use-after-teardown this guards against.
    QB_ABI_ANCHOR static bool &
    pool_alive() noexcept {
        thread_local bool alive = false;
        return alive;
    }

    // Thread_local RAII holder for the bucket free-lists. Its destructor runs at
    // thread exit and returns every parked block to the global allocator, so a
    // spawned worker thread does not leak its frame pool when it terminates.
    // Blocks were allocated bucket-sized (idx * kAlign) and cache-line aligned, and are
    // freed with the aligned -- UNSIZED -- ::operator delete; the size is a hint, not a contract.
    struct BucketPool {
        BucketArray heads{};
        BucketPool() noexcept {
            pool_alive() = true;
        }
        ~BucketPool() noexcept {
            pool_alive() = false;
            for (std::size_t i = 0; i < kMaxBucket; ++i) {
                void *p = heads[i];
                // (i + 1) * kAlign is the block size, deliberately NOT passed: see above.
                while (p) {
                    void *next = *static_cast<void **>(p);
                    wake_budget::release();
                    ::operator delete(p, std::align_val_t{kAlign});
                    p = next;
                }
                heads[i] = nullptr;
            }
        }
    };

    QB_ABI_ANCHOR static BucketPool &
    pool() noexcept {
        thread_local BucketPool pool;
        return pool;
    }
};

// Mixin helper: inherit from this (or paste via explicit forwarding) to get
// the pooled new/delete pair. We inject the operators via a macro rather
// than a CRTP base to keep the promise layout identical (coroutine frames
// are sensitive to promise size / alignment). Allocation carries no tracking metadata; each await records itself.
// A promise aligned past kAlign -- a task<T> or async_generator<T> of a T aligned past the cache line -- cannot take a
// pool block: its frame is a realigned block (allocate_realigned), counted in live_frames as a pooled one is, freed by
// both deletes alike. At or below kAlign the operators are what they were (Huly QB-1246). Pasted in a class named promise_type.
#define QB_CORO_PROMISE_POOLED_NEW_DELETE()                                                                   \
                                                                                                              \
private:                                                                                                      \
    friend struct ::qb::io::async::detail::foreign_place;                                                     \
    using qb_frame_allocator = ::qb::io::async::detail::CoroutineFrameAllocator;                              \
                                                                                                              \
public:                                                                                                       \
    static void *operator new(std::size_t sz) {                                                               \
        if constexpr (alignof(promise_type) > qb_frame_allocator::kAlign)                                     \
            return qb_frame_allocator::allocate_aligned_promise(sz, alignof(promise_type));                   \
        else                                                                                                  \
            return qb_frame_allocator::allocate(sz);                                                          \
    }                                                                                                         \
    static void operator delete(void *p, std::size_t sz) noexcept {                                           \
        if constexpr (alignof(promise_type) > ::qb::io::async::detail::CoroutineFrameAllocator::kAlign) {     \
            static_cast<void>(sz);                                                                            \
            ::qb::io::async::detail::wake_budget::release();                                                  \
            --::qb::io::async::detail::CoroutineFrameAllocator::live_frames;                                  \
            ::qb::io::async::detail::CoroutineFrameAllocator::deallocate_realigned(p);                        \
        } else                                                                                                \
            ::qb::io::async::detail::CoroutineFrameAllocator::deallocate(p, sz);                              \
    }                                                                                                         \
    static void operator delete(void *p) noexcept {                                                           \
        if constexpr (alignof(promise_type) > ::qb::io::async::detail::CoroutineFrameAllocator::kAlign) {     \
            ::qb::io::async::detail::wake_budget::release();                                                  \
            --::qb::io::async::detail::CoroutineFrameAllocator::live_frames;                                  \
            ::qb::io::async::detail::CoroutineFrameAllocator::deallocate_realigned(p);                        \
        } else {                                                                                              \
            ::qb::io::async::detail::wake_budget::release();                                                  \
            --::qb::io::async::detail::CoroutineFrameAllocator::live_frames;                                  \
            /* Unsized delete fallback (used when sized-deallocation is off).   */                            \
            /* We cannot recover the original bucket index, so we surrender the */                            \
            /* block to the global allocator — correct but slower. Modern C++20 */                            \
            /* compilers default to sized deallocation, so this path is cold.   */                            \
            /* Match allocate()'s aligned ::operator new.                       */                            \
            ::operator delete(p, std::align_val_t{::qb::io::async::detail::CoroutineFrameAllocator::kAlign}); \
        }                                                                                                     \
    }

/**
 * @brief Storage stand-in for a coroutine result type.
 *
 * `task<void>` is the framework's DEFAULT task type, but `void` is not an object type:
 * it cannot sit in a `std::tuple`, a `std::vector`, or a `std::optional`. Every aggregate
 * combinator that STORES per-branch results (`when_all`, `when_any(vector)`, `parallel`,
 * `parallel_map`) therefore has to route the result type through this trait instead of
 * using `Task::value_type` directly — otherwise the whole family rejects `task<void>` with
 * a hard compile error deep inside `<tuple>`/`<optional>` ("field has incomplete type
 * 'void'").
 *
 * `void` maps to `std::monostate`: a real, empty, default-constructible object type. That
 * keeps ONE uniform rule and preserves positional indexing for MIXED packs — e.g.
 * `co_await when_all(void_task(), int_task())` binds to `[std::monostate, int]` — instead
 * of silently renumbering the tuple when a branch happens to return nothing.
 *
 * Pair it with `if constexpr (std::is_void_v<...>)` at the `co_await`-and-store site: a
 * void branch is awaited for its effect and its slot is simply left value-initialised.
 */
template <typename T>
struct value_slot {
    using type = T;
};
template <>
struct value_slot<void> {
    using type = std::monostate;
};
template <typename T>
using value_slot_t = typename value_slot<T>::type;

/// Whether the last awaiter of a task holds the address it goes on from, or reads it from the coroutine's handle and is
/// empty: eight octets less in every frame (Huly QB-1455). `cl` gives an empty awaiter its own place in the frame, and
/// a child awaited there ends faster with the address at hand (Huly QB-1460). It is an argument of the awaiters'
/// templates: a program may link objects of cl and of clang-cl, and the two forms need two names. The form that holds
/// is an aggregate of that one address: with a base that kept the promise's for both tasks, cl made streams slower.
#if defined(_MSC_VER) && !defined(__clang__)
inline constexpr bool final_awaiter_holds_address = true;
#else
inline constexpr bool final_awaiter_holds_address = false;
#endif

/**
 * @brief Whether a promise takes the operand of `co_return` / `co_yield` by reference rather than by value.
 *
 * By value everywhere a compiler accepts the parameter: every operand shape then means what a by-value parameter
 * makes it mean. By reference (a `T const &` and a `T &&` overload) only where it does not: MSVC refuses a by-value
 * parameter whose type is aligned past 64 (error C2719), so before this a `task<T>`, `generator<T>` or
 * `async_generator<T>` of such a `T` did not compile there (Huly QB-1246). Measured with MSVC 19.51 on x64: a
 * by-value parameter aligned to 8, 16, 32 or 64 accepted, to 128 or 256 refused, for a free function and a member of
 * a class template alike. arm64 Windows is inferred, not measured (no arm64 toolchain on the measuring host); 32-bit
 * targets are not qb's. clang-cl accepts the by-value parameter, so cl and clang-cl declare different members for such
 * a `T`: a program must not link objects of the two that use one such `T` in a promise.
 */
#if defined(_MSC_VER) && !defined(__clang__)
template <typename T>
inline constexpr bool operand_by_reference = alignof(T) > 64;
#else
template <typename T>
inline constexpr bool operand_by_reference = false;
#endif

} // namespace detail

// schedule_via_current is defined in scheduler.h - include after this file
// or use the externally defined version

/**
 * @brief Coroutine task type for QB async operations
 *
 * task<T> is the primary return type for coroutines in the QB framework.
 * It integrates with the libev event loop for suspend/resume operations.
 *
 * USAGE GUIDELINES:
 * ================
 *
 * Basic Usage:
 * @code
 * qb::io::async::task<int> fetch_data() {
 *     co_await qb::io::async::sleep(std::chrono::milliseconds(100));
 *     co_return 42;
 * }
 * @endcode
 *
 * Spawning Tasks:
 * @code
 * auto run = []() -> qb::io::async::task<void> { std::printf("%d\n", co_await fetch_data()); };
 * qb::io::async::coro_scheduler().spawn(run);  // a task<void>, moved in, or a callable that returns one
 * @endcode
 *
 * Awaiting Tasks:
 * @code
 * task<void> caller() {
 *     int result = co_await fetch_data();  // Suspends until fetch_data completes
 *     std::cout << "Got: " << result << "\n";
 * }
 * @endcode
 *
 * CRITICAL: Lambda Coroutine Safety
 * ==================================
 * When creating coroutines from lambdas, avoid temporary lambda objects:
 *
 * WRONG - Dangling reference:
 * @code
 * for (int i = 0; i < 5; ++i) {
 *     tasks.push_back([&i]() -> task<int> {  // WRONG: captures &i
 *         co_await sleep(10ms);
 *         co_return i * 10;  // UNDEFINED: i may be out of scope
 *     }());
 * }
 * @endcode
 *
 * CORRECT - Pass by value:
 * @code
 * auto worker = [](int id) -> task<int> {  // id passed by value
 *     co_await sleep(10ms);
 *     co_return id * 10;
 * };
 * for (int i = 0; i < 5; ++i) {
 *     tasks.push_back(worker(i));  // Safe: i copied into parameter
 * }
 * @endcode
 *
 * @tparam T The return type of the coroutine (void for no return value)
 * @ingroup Coroutine
 */
template <typename T = void>
class task {
public:
    using value_type = T;

    /**
     * @brief Promise type for task<T> coroutines
     *
     * Implements the coroutine protocol for integration with libev.
     */
    struct promise_type {
        // Pooled frame allocation (see detail::CoroutineFrameAllocator).
        QB_CORO_PROMISE_POOLED_NEW_DELETE()

        /**
         * @brief Storage for the coroutine result
         *
         * CRITICAL: This variant MUST be explicitly initialized to index 0
         * (std::monostate) in the constructor. Without explicit initialization,
         * the variant may contain a default-constructed T, causing premature
         * ready state and undefined behavior.
         *
         * Index 0: no result yet (monostate) - INITIAL STATE
         * Index 1: success (T) - set by return_value()
         * Index 2: exception (exception_ptr) - set by unhandled_exception()
         */
        std::variant<std::monostate, T, std::exception_ptr> result_;

        /**
         * @brief Continuation handle for coroutine composition: resumed when this coroutine completes.
         */
        std::coroutine_handle<> continuation_;

        /// Always null, as it always was: a scheduler takes over a `task<void>` alone (`CoroutineScheduler::spawn()`).
        static constexpr CoroutineScheduler *scheduler_ = nullptr;

        /// While a coroutine that does not own this task awaits it (`co_await t` on an lvalue), the awaiter's link to
        /// this promise, which the frame's destruction clears (Huly QB-1243; detail::borrowed_task_awaiter, below).
        void **borrower_ = nullptr;

        /**
         * @brief Coroutine ID for debugging/tracing
         */
#ifdef QB_DEBUG_COROUTINES
        static inline std::atomic<std::size_t> next_id{0};
        std::size_t                            coro_id_ = next_id.fetch_add(1, std::memory_order_relaxed);
#endif

        /**
         * @brief Constructor - CRITICAL: Explicitly initializes result_ to monostate
         *
         * This explicit initialization is REQUIRED to prevent undefined behavior.
         * Without it, the variant may contain a default-constructed T instead of
         * std::monostate, causing is_ready() to return true prematurely.
         */
        promise_type()
            : result_(std::in_place_index<0>) {}

        /**
         * @brief Construct the task return object
         * @return task bound to this promise
         */
        task
        get_return_object() {
            return task{detail::handle_from_promise(*this)};
        }

        /**
         * @brief Initial suspension point
         *
         * Always suspend initially. The scheduler will resume when ready.
         * This allows proper scheduling and lifecycle management.
         */
        std::suspend_always
        initial_suspend() noexcept {
            return {};
        }

        /// What the last suspension waits on: it resumes the continuation, by symmetric transfer.
        template <bool Held, typename Promise>
        struct final_awaiter { // empty: what it held stood in every frame (Huly QB-1455)
            static final_awaiter
            of(Promise &) noexcept {
                return {};
            }

            bool
            await_ready() const noexcept {
                return false;
            }

            // awaiter-tracking: the coroutine is finishing, not parked
            std::coroutine_handle<>
            await_suspend(std::coroutine_handle<Promise> self) noexcept {
                // Awaited task: symmetric-transfer to the continuation,
                // avoiding stack overflow in deep chains. The awaiting
                // task<T> object owns and frees this frame. No detached end here: what a
                // scheduler takes over is a `task<void>`, whose own final awaiter has it.
                if (auto const continuation = detail::promise_of(self).continuation_)
                    return continuation;
                return std::noop_coroutine();
            }

            void
            await_resume() noexcept {}
        };

        /// The same with cl (detail::final_awaiter_holds_address): partial, as not every compiler takes a whole one here.
        template <typename Promise>
        struct final_awaiter<true, Promise> {
            std::coroutine_handle<> continuation_;

            static final_awaiter
            of(Promise &promise) noexcept {
                return {promise.continuation_};
            }

            bool
            await_ready() const noexcept {
                return false;
            }

            // awaiter-tracking: the coroutine is finishing, not parked
            std::coroutine_handle<>
            await_suspend(std::coroutine_handle<Promise>) noexcept {
                if (continuation_)
                    return continuation_;
                return std::noop_coroutine();
            }

            void
            await_resume() noexcept {}
        };

        /**
         * @brief Final suspension point
         *
         * Resumes the continuation if one exists, then destroys this coroutine.
         * Uses symmetric transfer for optimal performance.
         */
        final_awaiter<detail::final_awaiter_holds_address, promise_type>
        final_suspend() noexcept {
            return final_awaiter<detail::final_awaiter_holds_address, promise_type>::of(*this);
        }

        /**
         * @brief Handle unhandled exceptions
         *
         * Stores the exception for rethrowing in await_resume().
         */
        void
        unhandled_exception() noexcept {
            result_.template emplace<2>(std::current_exception());
        }

        /**
         * @brief Store the return value: the operand of `co_return`, taken as a by-value parameter takes it
         * @param value The value to return
         *
         * A member template only so that its parameter type is formed when it is chosen: MSVC raises C2719 on the
         * declaration of a by-value parameter aligned past 64 even when a constraint removes the overload. Where MSVC
         * would refuse it (detail::operand_by_reference), the two overloads below take the operand instead.
         */
        template <typename U = T>
        requires(!detail::operand_by_reference<U>)
        void
        return_value(std::type_identity_t<U> value) noexcept(std::is_nothrow_move_constructible_v<T>) {
            result_.template emplace<1>(std::move(value));
        }

        /**
         * @brief Store the return value, on MSVC for a T aligned past 64: an rvalue, an implicitly moved local, a
         *        braced list or a value converted to T -- moved in (a const rvalue takes the overload below)
         *
         * The noexcept of each call is what a by-value parameter gives it: the move's.
         */
        void
        return_value(T &&value) noexcept(std::is_nothrow_move_constructible_v<T>)
        requires(detail::operand_by_reference<T>)
        {
            result_.template emplace<1>(std::move(value));
        }

        /**
         * @brief Store the return value, on MSVC for a T aligned past 64: an lvalue or a const rvalue -- copied in
         *
         * The noexcept of each call is what a by-value parameter gives it: the copy's and the move's.
         */
        void
        return_value(T const &value) noexcept(std::is_nothrow_copy_constructible_v<T> && std::is_nothrow_move_constructible_v<T>)
        requires(detail::operand_by_reference<T>)
        {
            result_.template emplace<1>(value);
        }

        /// True once the coroutine has completed: its result is available (success or exception).
        [[nodiscard]] bool
        is_ready() const noexcept {
            return result_.index() != 0;
        }

        /**
         * @brief Check if the coroutine completed with an exception
         * @return true if an exception was thrown
         */
        [[nodiscard]] bool
        has_exception() const noexcept {
            return result_.index() == 2;
        }

        /**
         * @brief Get the return value
         * @return Reference to the stored value
         * @pre is_ready() && !has_exception()
         */
        T &
        value() noexcept {
            return std::get<1>(result_);
        }

        /**
         * @brief Get the stored exception
         * @return Reference to the exception pointer
         * @pre has_exception()
         */
        std::exception_ptr &
        exception() noexcept {
            return std::get<2>(result_);
        }

        /// The frame goes: so does its suspension record, when this thread tracks (Huly QB-71; coroutine/tracking.h),
        /// and the link of a coroutine still waiting on it that does not own it (Huly QB-1243).
        QB_CORO_PROMISE_DTOR_INLINE ~promise_type() {
            detail::track_frame_destroyed(detail::handle_from_promise(*this).address());
            if (borrower_) [[unlikely]]
                *borrower_ = nullptr;
#ifdef QB_DEBUG_COROUTINES
            QB_CORO_TRACE(coro_id_, "promise_destroyed");
#endif
        }
    };

    using handle_type = std::coroutine_handle<promise_type>;

    /// What a coroutine awaiting this task waits on (suspension tracking, coroutine/tracking.h).
    static constexpr char const *qb_suspension_kind = "task";

    /**
     * @brief Default-construct an empty task (null handle).
     * @details Owns nothing; `done()`/`await_ready()` are `true`. Used as a movable,
     *          assignable holder (e.g. a slot that later receives a real task, or is
     *          reset to release its frame). Never `co_await` an empty task.
     */
    task() noexcept
        : handle_(nullptr) {}

    /**
     * @brief Construct from a coroutine handle
     * @param h The coroutine handle
     * @private
     */
    explicit task(handle_type h) noexcept
        : handle_(h) {}

    /**
     * @brief Destructor
     *
     * Destroys the coroutine frame. The task must not be in the ready queue.
     */
    ~task() {
        if (handle_) {
            // Destroyed while still in flight (NOT at final_suspend) → a waker may have already
            // queued this frame in the scheduler (schedule_via_current); scrub it before freeing so
            // run_ready() cannot pop a dangling handle (UAF). Gated on !done(): the hot
            // completed-task teardown pays only one done() check. See forget_frame_if_current.
            if (!handle_.done()) {
                forget_frame_if_current(handle_);
            }
            handle_.destroy();
        }
    }

    /**
     * @brief Move constructor
     */
    task(task &&other) noexcept
        : handle_(std::exchange(other.handle_, {})) {}

    /**
     * @brief Move assignment
     * @details Takes the new frame first, then releases the old one (`std::unique_ptr::reset`'s
     *          order): a self-move leaves `handle_` unchanged -- the inner exchange empties it, the
     *          outer one puts it back -- and destroys nothing; a source living inside the released
     *          frame is emptied before that frame is freed (Huly QB-360).
     */
    task &
    operator=(task &&other) noexcept {
        if (const handle_type old = std::exchange(handle_, std::exchange(other.handle_, {}))) {
            if (!old.done()) {
                forget_frame_if_current(old); // see ~task: scrub a still-queued frame before free
            }
            old.destroy();
        }
        return *this;
    }

    // Non-copyable
    task(const task &)            = delete;
    task &operator=(const task &) = delete;

    /// `co_await t` on a task the awaiting coroutine does not own -- an lvalue -- borrows it (Huly QB-1243, below).
    auto operator co_await() & noexcept;
    /// A temporary or `std::move(t)` is awaited through the members that follow, as it always was.
    task &operator co_await() && noexcept;

    /**
     * @brief Awaitable: check if ready
     * @return true if coroutine is complete
     */
    [[nodiscard]] bool
    await_ready() const noexcept {
        if (!handle_)
            return true;
        if (handle_.done())
            return true;
        return detail::promise_of(handle_).is_ready();
    }

    /**
     * @brief Awaitable: set the continuation and return this task's handle (symmetric transfer: no recursion)
     * @param caller The coroutine awaiting this task, resumed when this coroutine completes (final_suspend)
     * @return Handle to resume
     * IMPLEMENTATION NOTE: defined inline to avoid a circular dependency with CoroutineScheduler.
     */
    std::coroutine_handle<>
    await_suspend(std::coroutine_handle<> caller) noexcept {
        detail::promise_of(handle_).continuation_ = caller;
        // Record LAST, after setting the continuation and before transferring. Tracking may be enabled after this
        // task was allocated, or reenabled while it lives, so every new await records independently of allocation.
        if (detail::tracking_on()) [[unlikely]]
            return detail::track_then(caller.address(), qb_suspension_kind, handle_.address(), handle_);
        // Symmetric transfer: return the handle to resume
        // The compiler will resume it directly without recursion
        return handle_;
    }

    /**
     * @brief Awaitable: get the result
     * @return The return value
     * @throws Any exception thrown by the coroutine
     *
     * The variant index is consulted explicitly. The old
     * path called `value()` → `std::get<1>(result_)`, which would throw
     * `std::bad_variant_access` if the coroutine happened to complete via
     * `unhandled_exception()` **and** the caller forgot to check
     * `has_exception()`. That can hide the real error. Here we always
     * surface the stored exception first.
     */
    T
    await_resume() {
        // Guard the empty/moved-from task: handle_ is null after a default-construct,
        // a move, or detach(). promise() on a null handle is UB (it dereferences a null
        // coroutine frame → SEGV in the result-variant access). Fail loudly instead.
        if (!handle_)
            throw std::logic_error("task<T>::await_resume called on an empty/moved-from task");
        auto &promise = detail::promise_of(handle_);
        if (promise.has_exception()) {
            std::rethrow_exception(promise.exception());
        }
        if (!promise.is_ready()) {
            // Should never happen: await_suspend must have kept us
            // suspended until the promise completed. Fail loudly rather
            // than hand back a garbage T via an uninitialised variant.
            throw std::logic_error("task<T>::await_resume called before the coroutine completed");
        }
        return std::move(promise.value());
    }

    /**
     * @brief Get the coroutine handle
     * @return The handle (may be null)
     */
    [[nodiscard]] handle_type
    handle() const noexcept {
        return handle_;
    }

    /**
     * @brief Detach the coroutine handle from this task
     * @return The handle (may be null)
     *
     * This transfers ownership of the handle to the caller.
     * The task will no longer own the handle and will not
     * destroy it in its destructor.
     */
    [[nodiscard]] handle_type
    detach() noexcept {
        return std::exchange(handle_, {});
    }

    /**
     * @brief Check if the coroutine has completed
     * @return true if done
     */
    [[nodiscard]] bool
    done() const noexcept {
        return !handle_ || handle_.done();
    }

    /**
     * @brief Check if the coroutine is valid
     * @return true if handle is not null
     */
    [[nodiscard]] explicit
    operator bool() const noexcept {
        return handle_ != nullptr;
    }

private:
    handle_type handle_;
};

namespace detail {
// Defined in scheduler.h, `inline` for the reason defer_frame_destruction() is: the hand-over of a completed spawned
// task<void> frame to the current scheduler for destruction, linked there through its own promise: it asks for no memory.
// It returns what the thread goes on with, nothing (`std::noop_coroutine()`), so that the end of a coroutine calls it last.
inline std::coroutine_handle<> defer_spawned_frame_destruction(std::coroutine_handle<> handle) noexcept;
} // namespace detail

/**
 * @brief Specialization for void return type
 * @ingroup Coroutine
 */
template <>
class task<void> {
public:
    using value_type = void;

    /// Promise type for task<void>
    struct promise_type {
        // Pooled frame allocation (see detail::CoroutineFrameAllocator).
        QB_CORO_PROMISE_POOLED_NEW_DELETE()

        /// The exception the body ended with: made once `failed_`, not before. An empty `std::exception_ptr` is not free:
        /// libc++ destroys it out of line, and MSVC makes, reads and destroys it by calls into its runtime, in each frame.
        union {
            std::exception_ptr exception_;
        };

        union {
            /// Continuation for coroutine composition
            std::coroutine_handle<> continuation_{};
            /// Once `deferred_`: the next frame of the same list. A spawned coroutine at its end continues nobody.
            promise_type *next_completed_;
        };

        /// Reads as the scheduler that resumes this coroutine (see `detail::running_scheduler`).
        static constexpr detail::running_scheduler scheduler_{};

        union {
            /// While a coroutine that does not own this task awaits it: the awaiter's link to this promise (see task<T>).
            void **borrower_ = nullptr;
            /// Once `deferred_`: the link that names this frame, its scheduler's or the previous frame's.
            promise_type **completed_in_;
        };

        /**
         * @brief Completion flag
         */
        bool completed_ = false;

        /// The body ended with an exception, which `exception_` holds.
        bool failed_ = false;

        /// A scheduler took the frame over (`spawn_tracked()`): nobody owns it, its end hands it back to be destroyed.
        bool spawned_ = false;

        /// A spawned frame that completed: it waits, in the list of the scheduler current then, to be destroyed.
        bool deferred_ = false;

#ifdef QB_DEBUG_COROUTINES
        static inline std::atomic<std::size_t> next_id{0};
        std::size_t                            coro_id_ = next_id.fetch_add(1, std::memory_order_relaxed);
#endif

        /// Declared, so that the promise is not an aggregate: a coroutine's promise is built from the coroutine's
        /// arguments whenever that is viable, and GCC, clang and clang-cl stored a first std::exception_ptr argument as
        /// this task's exception -- the co_await rethrew it without running the body (Huly QB-1246).
        promise_type() noexcept {}

        /// Ends the coroutine with @p failure.
        void
        fail(std::exception_ptr failure) noexcept {
            if (failed_) [[unlikely]] // by `end_cancelled`, then by what the end of the body let out
                std::destroy_at(std::addressof(exception_));
            std::construct_at(std::addressof(exception_), std::move(failure));
            failed_ = true;
        }

        task
        get_return_object() noexcept {
            return task{detail::handle_from_promise(*this)};
        }

        std::suspend_always
        initial_suspend() noexcept {
#ifdef QB_DEBUG_COROUTINES
            QB_CORO_TRACE(coro_id_, "initial_suspend");
#endif
            return {};
        }

        /// What goes on when the body has ended. @p self is alive throughout: its coroutine is suspended here.
        static std::coroutine_handle<>
        next_after(promise_type &self, std::coroutine_handle<promise_type> h) noexcept {
#ifdef QB_DEBUG_COROUTINES
            QB_CORO_TRACE(self.coro_id_, "final_suspend");
#endif
            // Awaited: symmetric-transfer to the continuation (owner frees
            // this frame). Detached (spawned): hand the frame to the
            // scheduler to destroy on the run_ready() drain — it has no
            // owner and cannot destroy itself here, so it would leak.
            if (self.continuation_)
                return self.continuation_;
            if (self.spawned_) {
                if (self.failed_) [[unlikely]]
                    return end_with_exception(self, h);
                return detail::defer_spawned_frame_destruction(h);
            }
            return std::noop_coroutine();
        }

        // …and no owner means no `await_resume()`, so a stored exception would
        // be destroyed unobserved. Report it rather than drop it.
        QB_NOINLINE static std::coroutine_handle<>
        end_with_exception(promise_type &self, std::coroutine_handle<> h) noexcept {
            report_detached_coroutine_exception(self.exception_);
            return detail::defer_spawned_frame_destruction(h);
        }

        /// What the last suspension waits on, as task<T>'s.
        template <bool Held, typename Promise>
        struct final_awaiter {
            static final_awaiter
            of(Promise &) noexcept {
                return {};
            }

            bool
            await_ready() const noexcept {
                return false;
            }

            // awaiter-tracking: the coroutine is finishing, not parked
            std::coroutine_handle<>
            await_suspend(std::coroutine_handle<Promise> h) noexcept {
                return next_after(detail::promise_of(h), h);
            }

            void
            await_resume() noexcept {}
        };

        /// The same with cl (detail::final_awaiter_holds_address): partial, as not every compiler takes a whole one here.
        template <typename Promise>
        struct final_awaiter<true, Promise> {
            Promise *promise_;

            static final_awaiter
            of(Promise &promise) noexcept {
                return {std::addressof(promise)};
            }

            bool
            await_ready() const noexcept {
                return false;
            }

            // awaiter-tracking: the coroutine is finishing, not parked
            std::coroutine_handle<>
            await_suspend(std::coroutine_handle<Promise> h) noexcept {
                return next_after(*promise_, h);
            }

            void
            await_resume() noexcept {}
        };

        final_awaiter<detail::final_awaiter_holds_address, promise_type>
        final_suspend() noexcept {
            return final_awaiter<detail::final_awaiter_holds_address, promise_type>::of(*this);
        }

        void
        unhandled_exception() noexcept {
            fail(std::current_exception());
        }

        void
        return_void() noexcept {
            completed_ = true;
        }

        [[nodiscard]] bool
        is_ready() const noexcept {
            return completed_ || failed_;
        }

        [[nodiscard]] bool
        has_exception() const noexcept {
            return failed_;
        }

        /// The frame goes: so does its suspension record, when this thread tracks (Huly QB-71; coroutine/tracking.h),
        /// and the link of a coroutine still waiting on it that does not own it (Huly QB-1243).
        QB_CORO_PROMISE_DTOR_INLINE ~promise_type() {
            detail::track_frame_destroyed(detail::handle_from_promise(*this).address());
            assert((!deferred_ || !borrower_) && "destroyed while it waits in a list of completed frames");
            if (failed_) [[unlikely]]
                std::destroy_at(std::addressof(exception_));
            if (borrower_) [[unlikely]]
                *borrower_ = nullptr;
#ifdef QB_DEBUG_COROUTINES
            QB_CORO_TRACE(coro_id_, "promise_destroyed");
#endif
        }
    };

    using handle_type = std::coroutine_handle<promise_type>;

    /// What a coroutine awaiting this task waits on (suspension tracking, coroutine/tracking.h).
    static constexpr char const *qb_suspension_kind = "task";

    /** @brief Default-construct an empty task (null handle); owns nothing. */
    task() noexcept
        : handle_(nullptr) {}

    explicit task(handle_type h) noexcept
        : handle_(h) {}

    ~task() {
        if (handle_) {
            // See task<T>::~task: scrub a still-in-flight frame from the scheduler before freeing
            // it, so a waker that already queued it cannot leave a dangling handle for run_ready().
            if (!handle_.done()) {
                forget_frame_if_current(handle_);
            }
            handle_.destroy();
        }
    }

    task(task &&other) noexcept
        : handle_(std::exchange(other.handle_, {})) {}

    // Same order as task<T>::operator=(task&&): take the new frame, then release the old one, so a
    // self-move destroys nothing (Huly QB-360).
    task &
    operator=(task &&other) noexcept {
        if (const handle_type old = std::exchange(handle_, std::exchange(other.handle_, {}))) {
            if (!old.done()) {
                forget_frame_if_current(old); // see ~task: scrub a still-queued frame before free
            }
            old.destroy();
        }
        return *this;
    }

    task(const task &)            = delete;
    task &operator=(const task &) = delete;

    /// `co_await t`, t an lvalue: a borrow (see task<T>, Huly QB-1243).
    auto operator co_await() & noexcept;
    /// A temporary or `std::move(t)`: awaited through the members below, as it always was.
    task &operator co_await() && noexcept;

    [[nodiscard]] bool
    await_ready() const noexcept {
        if (!handle_)
            return true;
        if (handle_.done())
            return true;
        return detail::promise_of(handle_).is_ready();
    }

    /**
     * @brief Awaitable: set the continuation and return this task's handle (symmetric transfer: no recursion)
     * @param caller The coroutine awaiting this task, resumed when this coroutine completes (final_suspend)
     * @return Handle to resume
     * IMPLEMENTATION NOTE: defined inline to avoid a circular dependency with CoroutineScheduler.
     */
    std::coroutine_handle<>
    await_suspend(std::coroutine_handle<> caller) noexcept {
        assert(!detail::promise_of(handle_).deferred_ && "a spawned coroutine at its end continues nobody");
        detail::promise_of(handle_).continuation_ = caller;
        // Record this await even if tracking was enabled after allocation, as in task<T>::await_suspend.
        if (detail::tracking_on()) [[unlikely]]
            return detail::track_then(caller.address(), qb_suspension_kind, handle_.address(), handle_);
        // Symmetric transfer: return the handle to resume
        return handle_;
    }

    void
    await_resume() {
        // Guard the empty/moved-from task (see task<T>::await_resume): promise() on a
        // null handle is UB. Fail loudly instead of dereferencing a null frame.
        if (!handle_)
            throw std::logic_error("task<void>::await_resume called on an empty/moved-from task");
        if (detail::promise_of(handle_).has_exception()) {
            std::rethrow_exception(detail::promise_of(handle_).exception_);
        }
    }

    [[nodiscard]] handle_type
    handle() const noexcept {
        return handle_;
    }

    /**
     * @brief Detach the coroutine handle from this task
     * @return The handle (may be null)
     *
     * This transfers ownership of the handle to the caller.
     * The task will no longer own the handle and will not
     * destroy it in its destructor.
     */
    [[nodiscard]] handle_type
    detach() noexcept {
        return std::exchange(handle_, {});
    }

    [[nodiscard]] bool
    done() const noexcept {
        return !handle_ || handle_.done();
    }
    [[nodiscard]] explicit
    operator bool() const noexcept {
        return handle_ != nullptr;
    }

private:
    handle_type handle_;
};

namespace detail {
/**
 * @brief What `co_await t` on a task LVALUE returns: the await of a task by a coroutine that does not own it -- a
 *        member, a slot of a shared state, a variable of an outer scope (Huly QB-1243).
 * @details A task awaited as a temporary (`co_await make()`) lives in the awaiting frame: destroying that frame
 *          destroys the task, continuation and all. A task held elsewhere outlives an awaiting frame its scheduler
 *          destroys -- `reset_coro_scheduler()`, `recycle_coro_scheduler()`, a `VirtualCore`'s end -- and its
 *          continuation named the freed frame, which its completion resumed. This awaiter is a temporary of the
 *          `co_await` expression, so it lives in the awaiting frame, and it links the two frames while it waits:
 *          destroyed before the task completes, it clears the task's continuation (the task then finishes into
 *          nothing and its owner destroys it, as before); the task's frame, destroyed first, cuts the link
 *          (`promise_type::borrower_`). `co_await std::move(t)` is no borrow: `t` is awaited in place -- not moved
 *          out of its holder -- through its own members, as before 3.4, so a coroutine that awaits a task it does not
 *          own must name it as an lvalue. A task still unfinished must not be awaited again: a second await resumes it
 *          where it is parked, as an await of a started task always did; one whose borrower was destroyed finishes into
 *          nothing and is its owner's to destroy. Not copyable: a copy would share the link.
 */
template <typename Task>
class borrowed_task_awaiter {
public:
    explicit borrowed_task_awaiter(Task &borrowed) noexcept
        : task_(borrowed) {}
    borrowed_task_awaiter(borrowed_task_awaiter const &)            = delete;
    borrowed_task_awaiter(borrowed_task_awaiter &&)                 = delete;
    borrowed_task_awaiter &operator=(borrowed_task_awaiter const &) = delete;
    borrowed_task_awaiter &operator=(borrowed_task_awaiter &&)      = delete;

    /// Destroyed while it waits -- its frame destroyed -- the task must not resume that frame; destroyed after the task
    /// resumed it, at the end of the full-expression holding the `co_await`, the task's frame keeps no link to this one.
    ~borrowed_task_awaiter() {
        if (awaited_) {
            auto *const promise = static_cast<typename Task::promise_type *>(awaited_);
            if (promise->borrower_ == &awaited_) { // still this await's link, not one a later await took over
                promise->continuation_ = nullptr;
                promise->borrower_     = nullptr;
            }
        }
    }

    [[nodiscard]] bool
    await_ready() const noexcept {
        return task_.await_ready();
    }

    // awaiter-tracking: delegates to task::await_suspend, which records the suspension (its gated tail record)
    std::coroutine_handle<>
    await_suspend(std::coroutine_handle<> caller) noexcept {
        auto &promise     = promise_of(task_.handle());
        awaited_          = std::addressof(promise);
        promise.borrower_ = &awaited_;
        return task_.await_suspend(caller);
    }

    /// The task completed and resumed this frame. The link goes with this awaiter, at the end of the full-expression
    /// holding the `co_await` -- the task's frame is still alive then, at its final suspension, unless its owner
    /// destroyed it, which cut the link.
    decltype(auto)
    await_resume() {
        return task_.await_resume();
    }

private:
    Task &task_;
    void *awaited_ = nullptr; ///< the awaited promise while this waits on it; nulled by that frame's destruction
};
} // namespace detail

template <typename T>
auto
task<T>::operator co_await() & noexcept {
    return detail::borrowed_task_awaiter<task<T>>{*this};
}

template <typename T>
task<T> &
task<T>::operator co_await() && noexcept {
    return *this;
}

inline auto
task<void>::operator co_await() & noexcept {
    return detail::borrowed_task_awaiter<task<void>>{*this};
}

inline task<void> &
task<void>::operator co_await() && noexcept {
    return *this;
}

namespace detail {
template <typename R>
inline constexpr bool made_a_task = false;
template <typename T>
inline constexpr bool made_a_task<task<T>> = true;

/// The task of a callable that threw instead of answering: it fails with that exception, as a body does, once resumed.
template <typename Task>
Task
failed_task(std::exception_ptr failure) {
    co_await std::suspend_never{};
    std::rethrow_exception(std::move(failure));
}

/// What a callable answered, called as this is built; `called` says the rest. A task: the loop starts at it, and its end
/// resumes the owner.
template <typename Made, bool = made_a_task<Made>>
class made_by_call {
    Made _made;

    template <typename Call>
    QB_GNU_ALWAYS_INLINE static Made
    make(Call &call) {
        try {
            return call();
        } catch (std::bad_alloc const &) {
            throw;
        } catch (...) {
            return failed_task<Made>(std::current_exception());
        }
    }

public:
    static constexpr bool        is_task            = true;
    static constexpr char const *qb_suspension_kind = "task";

    template <typename Call>
    QB_GNU_ALWAYS_INLINE explicit made_by_call(Call call)
        : _made(make(call)) {}

    [[nodiscard]] bool
    await_ready() const noexcept {
        return false;
    }
    void
    await_suspend(std::coroutine_handle<task<void>::promise_type> owner) noexcept {
        track_suspension(owner.address(), qb_suspension_kind, _made.handle().address());
        std::coroutine_handle<> first = owner;
        if (_made && !_made.done()) [[likely]] {
            promise_of(_made.handle()).continuation_ = owner;
            first                                    = _made.handle();
        }
        promise_of(owner).continuation_ = first;
    }
    void
    await_resume() {
        static_cast<void>(_made.await_resume());
    }
};

/// An answer that is no task: the loop resumes the owner, which awaits it itself.
template <typename Made>
class made_by_call<Made, false> {
    using stored_t = std::conditional_t<std::is_reference_v<Made>, std::add_pointer_t<Made>, std::remove_const_t<Made>>;

    union {
        stored_t           _made;
        std::exception_ptr _failure;
    };
    bool _failed = false;

public:
    static constexpr bool        is_task            = false;
    static constexpr char const *qb_suspension_kind = "task";

    template <typename Call>
    explicit made_by_call(Call call) {
        try {
            if constexpr (std::is_reference_v<Made>) {
                auto &&answer = call(); // an rvalue reference has no address to give before it has a name
                ::new (static_cast<void *>(std::addressof(_made))) stored_t(std::addressof(answer));
            } else
                ::new (static_cast<void *>(std::addressof(_made))) stored_t(call());
        } catch (std::bad_alloc const &) {
            throw;
        } catch (...) {
            ::new (static_cast<void *>(std::addressof(_failure))) std::exception_ptr(std::current_exception());
            _failed = true;
        }
    }
    made_by_call(made_by_call const &)            = delete;
    made_by_call &operator=(made_by_call const &) = delete;
    ~made_by_call() {
        if (_failed)
            std::destroy_at(std::addressof(_failure));
        else
            std::destroy_at(std::addressof(_made));
    }

    [[nodiscard]] bool
    await_ready() const noexcept {
        return false;
    }
    void
    await_suspend(std::coroutine_handle<task<void>::promise_type> owner) noexcept {
        track_suspension(owner.address(), qb_suspension_kind, nullptr);
        promise_of(owner).continuation_ = owner;
    }
    void
    await_resume() const {
        if (_failed)
            std::rethrow_exception(_failure);
    }

    /// The answer, for the owner to await once the loop has resumed it.
    [[nodiscard]] Made &&
    answer() noexcept {
        if constexpr (std::is_reference_v<Made>)
            return static_cast<Made &&>(*_made);
        else
            return static_cast<Made &&>(_made);
    }
};

/**
 * @brief The answer of a spawned callable: asked for in the call that spawns it, awaited in the loop (Huly QB-1306).
 * @details A coroutine that owns the callable declares this first -- `detail::called made{fn};`, outside any `try` of its
 *          own -- and `spawn_called()` runs that coroutine up to its `co_await made`: the callable is called there, in the
 *          frame that keeps it. An allocation it is refused, its own coroutine's frame above all, leaves the owner before
 *          a scheduler has it and goes to the caller of `spawn()`. Any other exception is the coroutine's: it is thrown
 *          where `made` is awaited, in the loop, as an exception of the body is. Suspended there, the owner tells
 *          `spawn_called()` through its promise, which continues nobody, what the loop resumes first: one resume each, as
 *          when the owner made the call in the loop.
 */
template <typename F, typename... Args>
struct called : made_by_call<std::invoke_result_t<F &, Args &...>> {
    QB_GNU_ALWAYS_INLINE explicit called(F &fn, Args &...args)
        : called::made_by_call([&]() -> decltype(auto) { return fn(args...); }) {}
};
template <typename F, typename... Args>
called(F &, Args &...) -> called<F, Args...>;
} // namespace detail

} // namespace qb::io::async

// The two free functions declared near the top of this file (defer_frame_destruction,
// forget_frame_if_current) are DEFINED in scheduler.h, which cannot be included above because it
// needs a complete task<T>. Pulling it here -- after task<T> is complete, still inside the guard
// -- is the position that works in BOTH orders: entering through task.h completes task<T> and
// then scheduler.h; entering through scheduler.h reaches task.h at its own #include "task.h", and
// this include is a no-op because scheduler.h's own guard is already set.
//
// Without it, task.h ALONE (and generator.h, which calls forget_frame_if_current and includes
// only task.h) compiles clean and cannot link ~task<T> -- i.e. cannot destroy the very type the
// header exists to provide. `-c` and `-fsyntax-only` both pass; only a link says so. Adding
// `inline` to the declarations is necessary (it is the ODR fix and it re-arms
// -Wundefined-inline) but NOT sufficient: an inline function must be defined in every TU that
// uses it, and that is what this include guarantees.
#include "scheduler.h"

#endif // QB_IO_ASYNC_COROUTINE_TASK_H
