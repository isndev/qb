/**
 * @file qb/io/async/coroutine/cancellation.h
 * @brief Cancellation support for coroutines
 *
 * This file provides cancellation mechanisms for coroutines:
 * - cancellation_token: Signal cancellation to operations
 * - cancellable_task: Wrapper that checks cancellation
 * - check_cancelled: Awaiter for cancellation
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

#ifndef QB_IO_ASYNC_COROUTINE_CANCELLATION_H
#define QB_IO_ASYNC_COROUTINE_CANCELLATION_H

#include "combinators.h" // when_any / timeout_error — with_deadline() below is built on both
#include "scheduler.h"
#include "task.h"
#include "utils.h"
// No <mutex> / <atomic> needed: cancellation_token is designed for same-thread
// use only (one qb-io VirtualCore thread). Cross-thread cancellation must go
// through the qb actor event system — an actor on Thread B sends a Cancel event
// to the actor on Thread A, which then calls token.cancel() on its own thread.
#include <qb/system/time.h> // qb::duration
#include <algorithm>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <functional>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace qb::io::async {

/**
 * @brief Exception thrown when operation is cancelled
 */
class cancelled_error : public std::runtime_error {
public:
    cancelled_error()
        : std::runtime_error("Operation was cancelled") {}
};

// Forward declaration
class cancellation_token;

namespace detail {
// Internal factory used by ScopedCoroContext; no addition to the public token API.
inline cancellation_token linked_child_token(const cancellation_token &parent);
} // namespace detail

/**
 * @brief Tag type to construct an empty (state-less) cancellation_token without allocation.
 * @details
 * An empty token owns no shared state, never cancels, and allocates nothing. It is the
 * lazy placeholder of `qb::Actor`'s coroutine scope until a real token is first needed, and
 * the default of `with_deadline()` and `repeat_while()`. Querying (`is_cancelled`) or
 * `cancel()`-ing it is a safe no-op and `link()` links nothing: an awaiter that only a
 * cancellation can wake (`check_cancelled()`) waits forever on an empty token.
 */
struct null_token_t {
    explicit constexpr null_token_t() noexcept = default;
};

/** @brief Inline constexpr tag value; see `qb::io::async::null_token_t`. */
inline constexpr null_token_t null_token{};

/**
 * @brief Token for coordinating cancellation across coroutines
 *
 * A cancellation_token can be shared between multiple coroutines.
 * When cancel() is called, all coroutines checking this token
 * will be notified and can gracefully exit.
 *
 * Usage:
 * @code
 * cancellation_token token;
 *
 * // Spawn worker
 * coro_scheduler().spawn(worker_task(token));
 *
 * // Later, cancel it
 * token.cancel();
 * @endcode
 */
class cancellation_token {
public:
    /// Opaque registration id returned by `on_cancel`, accepted by `remove_on_cancel`.
    /// `0` means "not registered" (empty token, or fired inline because already cancelled).
    using id_type = std::uint64_t;

    /**
     * @brief Zero-allocation cancel hook: an intrusive list node the caller EMBEDS in the
     *        object that must learn about cancellation, typically an awaiter living in a
     *        coroutine frame that always deregisters itself on completion.
     * @details `on_cancel` is the general, owning API — a `std::function` stored in the token,
     *          found again by its id in O(1) — and the right one for a callback that genuinely
     *          lives for the token's lifetime. An awaiter is the opposite shape: it registers on
     *          every suspension and deregisters on every completion, so on a hot request path
     *          (`qb::ask`, one per work unit) the `std::function` construction and the token's
     *          bookkeeping are pure overhead. `link()` / `unlink()` are O(1) pointer splices that
     *          touch no allocator. The node must outlive its registration (unlink before
     *          destruction) and `fire` must not throw. Hooks fire in unspecified order relative
     *          to each other and BEFORE the `on_cancel` callbacks.
     * @note A null fire is reserved for factory-owned internal nodes. Public link requires
     *       non-null fire/ctx; callers must not manufacture internal propagation nodes.
     */
    struct cancel_hook {
        void (*fire)(void *ctx) noexcept = nullptr; ///< invoked once by `cancel()`, after detach.
        void        *ctx                 = nullptr; ///< handed back to `fire`.
        cancel_hook *prev                = nullptr;
        cancel_hook *next                = nullptr;

        /** @brief Registered on some token and not yet fired or unlinked. */
        [[nodiscard]] bool
        linked() const noexcept {
            return next != nullptr;
        }
        /**
         * @brief Detach from the token, O(1); idempotent, legal after the token was cancelled
         *        (already detached) and from INSIDE a firing hook — `cancel()` detaches a node
         *        before invoking it, so the walk never holds a pointer to a node that can go.
         */
        void
        unlink() noexcept {
            if (!next)
                return;
            prev->next = next;
            next->prev = prev;
            prev = next = nullptr;
        }
    };

    /**
     * @brief Where a token keeps its `on_cancel` callbacks (in 3.3.0 a `std::vector` of `(id, std::function)` pairs).
     * @details Introspection, as `state` is: `size()` and `empty()` count the callbacks registered. A callable stays at
     *          the address it was registered at until it is destroyed: the slots grow by segments that never move --
     *          one, then one as large as all before it each time -- so the token runs no user code (a callable's
     *          call or destructor) while it rewrites its books, and none to grow them. `cancel()` and the destruction
     *          of an uncancelled token visit every slot the token ever used -- a freed slot is taken again before
     *          a new one --, and the destruction after a `cancel()` that ran every callback visits none.
     */
    class callback_slots {
    public:
        /// A callback's place. Its word: the id while registered; free, the next generation `<< 32`, the free bit and
        /// its own index -- on the free list, its link sits in `callable`; reserved, on no list --; retired or run:
        /// `none`. A word with the free bit names no registration.
        struct slot {
            id_type word;
            alignas(std::function<void()>) unsigned char callable[sizeof(std::function<void()>)];
        };
        static constexpr std::uint32_t free_bit = std::uint32_t{1} << 31; ///< an index stays below it
        static constexpr id_type       none     = ~id_type{0};            ///< neither registered nor free

        callback_slots() noexcept                         = default;
        callback_slots(const callback_slots &)            = delete;
        callback_slots &operator=(const callback_slots &) = delete;
        ~callback_slots() noexcept { ///< destroys the callables still registered, then the segments
            if (!_first)
                return;
            if (!_first->later && !registered(_first->zero))
                delete _first;
            else
                release();
        }

        /// The callbacks registered (as `size()` of 3.3.0's vector); O(slots taken).
        [[nodiscard]] std::size_t size() const noexcept;
        [[nodiscard]] bool
        empty() const noexcept {
            return size() == 0;
        }
        /// The slots taken: the most callbacks registered at once; none once `cancel()` has run them all.
        [[nodiscard]] std::uint32_t
        taken() const noexcept {
            return _taken;
        }
        /// The slot at `index` (< `taken()`), where it has been since it was first taken.
        [[nodiscard]] slot &at(std::uint32_t index) const noexcept;

    private:
        friend class cancellation_token;
        // Segment 0 is slot 0; segment k > 0 holds slots 2^(k-1) up to 2^k - 1 and sits at `later[k - 1]`. The table
        // `later` comes with segment 1 and has room for segments 1 to 4 (slots 1 to 15); past them, a table with room
        // for all 31 comes with segment 5 and takes over: the last index, free_bit - 1, is in segment 31.
        struct first_block {
            slot **later; // the table, or null while one slot was ever taken
            slot   zero;
        };
        struct small_table {
            slot *segments[4];
            slot  one;
        };
        struct large_table {
            slot *segments[31];
            slot  five[16];
        };
        static small_table *
        small_of(slot **segments) noexcept { // segment 1 sits in the small table, which stays when the large takes over
            return reinterpret_cast<small_table *>(reinterpret_cast<char *>(segments[0]) - offsetof(small_table, one));
        }
        slot &grow(std::uint32_t index); // the slot after the last taken, its segment allocated if it starts one
        void  release() noexcept;        // the destructor's work, unless slot 0 alone was taken and is not registered
        /// Every slot taken, in order, segment by segment; `visit` may run user code: nothing it can do moves a slot.
        template <typename Visit>
        void
        for_each_taken(Visit &&visit) const {
            const std::uint32_t taken = _taken; // no slot is taken while `cancel()` walks: the token is cancelled
            if (taken == 0)
                return;
            visit(_first->zero);
            slot *const *segment = _first->later;
            for (std::uint32_t start = 1; start < taken; start <<= 1, ++segment)
                for (slot *s = *segment, *const end = s + std::min(start, taken - start); s != end; ++s)
                    visit(*s);
        }
        static bool
        registered(const slot &s) noexcept {
            return (static_cast<std::uint32_t>(s.word) & free_bit) == 0;
        }

        first_block  *_first{nullptr}; ///< null until the first registration
        slot         *_free{nullptr};  ///< the first free slot; unread once cancelled
        std::uint32_t _taken{0};       ///< slots ever taken
    };

    // Plain bool and no mutex: single-thread cooperative scheduler.
    // cancel() and on_cancel() are always called on the same VirtualCore thread.
    struct state {
        state() noexcept {
            hooks.next = hooks.prev = &hooks;
        }
        state(const state &)            = delete;
        state &operator=(const state &) = delete;
        ~state() noexcept; // detaches hooks before callback members are destroyed

        /// Intrusive reference count, deliberately NOT atomic. Every copy of a token lives
        /// and dies on the one thread that owns the state (the rule above, which every other
        /// field of this struct already relies on), so an atomic count bought no safety and
        /// cost a full fence per copy: a `lock`-prefixed RMW drains the store buffer on x86,
        /// and this state used to sit behind a `std::shared_ptr`, whose count is atomic in
        /// any process that has ever started a thread. MEASURED on savina/bank-transaction
        /// (1000 actors, one `qb::ask` per transfer, one core, Linux x86-64, `perf`): the
        /// `ScopedCoroContext` that `qb::ask` takes by value — one copy into the ask frame,
        /// one release at its end — was 29 % of the core's time, 24 % on the single
        /// `lock xadd` of `_Sp_counted_base::_M_release` alone, the hottest instruction in
        /// the program; and every `spawn` paid three more such pairs (context into the
        /// wrapper frame, context into the user frame, the coroutine census cell). A plain
        /// increment is one register op.
        std::uint32_t refs{1};
        bool          cancelled{false};
        bool          firing{false};       ///< `cancel()` is walking `callbacks` in place (see remove_on_cancel).
        bool          _child_links{false}; ///< internal deletion discriminator; layout not yet certified
        id_type       next_id{0};          ///< the id the last registration got; 0: none yet
        /// Circular list of `cancel_hook`s, this sentinel included; empty when it points to itself.
        cancel_hook hooks;
        // Each callback under its id `generation << 32 | index`, the index of its slot; a removal frees the slot under
        // the next generation, retired (`none`) after the last one, so an id is issued once in the token's life.
        callback_slots callbacks;
        /// The callbacks registered: the slots whose word is an id (free, retired and run ones are not).
        [[nodiscard]] std::size_t live_callbacks() const noexcept;
    };

private:
    friend cancellation_token detail::linked_child_token(const cancellation_token &parent);

    struct child_state final : state {
        cancel_hook parent_hook{};

        child_state() noexcept {
            _child_links = true;
            // Null fire is reserved for this internally-spliced propagation node.
            // It must NEVER enter public link(), whose cancelled path invokes fire.
            parent_hook.ctx = this;
        }
        ~child_state() noexcept {
            unlink_parent();
        }

        void
        unlink_parent() noexcept {
            parent_hook.unlink();
        }
    };

    state *_state{nullptr};

    static void
    acquire(state *s) noexcept {
        if (s)
            ++s->refs;
    }
    static void
    release(state *s) noexcept {
        if (s && --s->refs == 0) {
            if (s->_child_links)
                delete static_cast<child_state *>(s);
            else
                delete s;
        }
    }

    struct state_keep {
        state *value;
        explicit state_keep(state *s) noexcept
            : value(s) {
            acquire(value);
        }
        state_keep(const state_keep &)            = delete;
        state_keep &operator=(const state_keep &) = delete;
        ~state_keep() noexcept {
            release(value);
        }
    };

    // No callbacks, allocation or strong cross-state ownership in these splices.
    static void
    splice_internal(state *s, cancel_hook &hook) noexcept {
        cancel_hook &head = s->hooks;
        hook.prev         = &head;
        hook.next         = head.next;
        head.next->prev   = &hook;
        head.next         = &hook;
    }

    static void
    detach_hooks(cancel_hook &head) noexcept {
        while (head.next != &head) {
            cancel_hook *const h    = head.next;
            const auto         fire = h->fire;
            void *const        ctx  = h->ctx;
            h->unlink();
            if (!fire)
                static_cast<child_state *>(ctx)->unlink_parent();
            // Detach-only teardown; no node access after its child is disconnected.
        }
    }
    static void
    detach_state_hooks(state *s) noexcept {
        detach_hooks(s->hooks);
    }

    struct cancel_exit {
        state       *value;
        cancel_hook &children;
        ~cancel_exit() noexcept {
            // This guard dies before the local sentinel and before the state keep.
            // Pending descendants are disconnected, not universally notified.
            detach_hooks(children);
            detach_state_hooks(value);
        }
    };
    struct firing_scope {
        state *value;
        bool   previous;
        explicit firing_scope(state *s) noexcept
            : value(s)
            , previous(s->firing) {
            s->firing = true;
        }
        ~firing_scope() noexcept {
            value->firing = previous;
        }
    };

    static void
    cancel_state(state *snapshot) {
        if (!snapshot || snapshot->cancelled)
            return;
        state_keep  keep(snapshot); // retained before user code, released after both heads are empty
        cancel_hook children{};     // stack sentinel, never inserted into public state
        children.next = children.prev = &children;
        cancel_exit detach{snapshot, children};
        if (snapshot->_child_links)
            static_cast<child_state *>(snapshot)->unlink_parent();
        snapshot->cancelled = true;

        // Partition without callbacks/allocation. A saved next is safe ONLY in
        // this no-user-code pass; the dispatch loops below always read a fresh head.
        for (cancel_hook *h = snapshot->hooks.next; h != &snapshot->hooks;) {
            cancel_hook *const next = h->next;
            if (!h->fire) {
                h->unlink();
                h->prev             = children.prev;
                h->next             = &children;
                children.prev->next = h;
                children.prev       = h;
            }
            h = next;
        }

        // Every still-linked public hook is noexcept and is dispatched before
        // descendant propagation can throw. A hook may legitimately unlink a
        // sibling or destroy children now linked into the stable local sentinel.
        while (snapshot->hooks.next != &snapshot->hooks) {
            cancel_hook *const h    = snapshot->hooks.next;
            const auto         fire = h->fire;
            void *const        ctx  = h->ctx;
            h->unlink();
            fire(ctx);
        }
        while (children.next != &children) {
            cancel_hook *const h   = children.next;
            void *const        ctx = h->ctx;
            h->unlink();
            cancel_state(static_cast<child_state *>(ctx));
            // No h/ctx/sibling use after propagation; a callback may free them.
        }
        firing_scope firing(snapshot);
        auto        &slots = snapshot->callbacks; // in their order; none is taken once cancelled, none ever moves
        slots.for_each_taken([](callback_slots::slot &slot) {
            if (callback_slots::registered(slot))
                run_unregistered(slot); // out of the books first: removing it from here on does nothing
        });
        slots._taken = 0; // every callback ran: none is left for the state's destruction to visit
        // On exception, restore firing and detach all pending descendants before
        // the local sentinel dies; the keep outlives all cleanup and user callbacks.
    }

    static cancellation_token
    plain_cancelled() {
        cancellation_token result;
        result._state->cancelled = true;
        return result;
    }

public:
    cancellation_token()
        : _state(new state) {}

    /**
     * @brief Construct an empty token: no shared state, no allocation.
     * @details Use `qb::io::async::null_token`. An empty token never cancels and is the
     *          lazy placeholder for `Actor`'s coroutine scope. @see null_token_t
     */
    explicit cancellation_token(null_token_t) noexcept {}

    cancellation_token(const cancellation_token &other) noexcept
        : _state(other._state) {
        acquire(_state);
    }
    cancellation_token(cancellation_token &&other) noexcept
        : _state(std::exchange(other._state, nullptr)) {}
    // The token names its new state, or none, before the old one goes: a callable that the old state's destruction
    // destroys and that reaches this token finds it so, never naming a state being destroyed.
    cancellation_token &
    operator=(const cancellation_token &other) noexcept {
        acquire(other._state); // before the release, so self-assignment cannot free the state
        release(std::exchange(_state, other._state));
        return *this;
    }
    cancellation_token &
    operator=(cancellation_token &&other) noexcept {
        if (this != &other)
            release(std::exchange(_state, std::exchange(other._state, nullptr)));
        return *this;
    }
    QB_GNU_ALWAYS_INLINE ~cancellation_token() {
        release(std::exchange(_state, nullptr));
    }

    /** @brief True iff this token owns shared state (i.e. is **not** empty). */
    [[nodiscard]] explicit
    operator bool() const noexcept {
        return _state != nullptr;
    }

    /**
     * @brief Cancel all operations using this token.
     *
     * Must be called on the same VirtualCore thread as the coroutines using
     * this token. For cross-thread cancellation, send a qb actor event to the
     * owning thread and call cancel() from its event handler.
     *
     * @details The hooks first, then the linked children, then the callbacks in the order of their
     *          slots: a registration takes the slot a removal freed before a new one, so a callback may
     *          run before one registered earlier. Each runs where it was registered, leaves the books
     *          first and is destroyed after its call, so a `remove_on_cancel(id)` issued while they run
     *          (by an awaiter a previous callback tore down) still finds the ones not reached: *a callback
     *          is never invoked after `remove_on_cancel` returned*, even mid-`cancel()`, which every awaiter
     *          registered by `on_cancel` relies on. It visits every slot the token ever used -- a freed slot
     *          is taken again before a new one --, and once it has run every callback it leaves none for the
     *          state's destruction to visit. Before this held, each awaiter carried a
     *          `std::shared_ptr<bool>` liveness flag captured into its callback -- a heap control
     *          block and a closure on EVERY `qb::ask`, semaphore park and `check_cancelled`.
     */
    void
    cancel() {
        // Read this object's state once: callbacks may destroy the token object.
        state *const snapshot = _state;
        cancel_state(snapshot);
    }

    bool
    is_cancelled() const noexcept {
        return _state && _state->cancelled;
    }

    /**
     * @brief Register a callback invoked when cancel() is called.
     *
     * If already cancelled, the callback is invoked immediately (same thread). O(1) whatever the
     * number of callbacks registered on the token: a free slot, or a new one, never moved after.
     * @return A registration id for `remove_on_cancel`, or `0` if the token is empty or was
     *         already cancelled (callback ran inline / was dropped — nothing to deregister).
     * @pre During the registration the token moves the callable into its slot and may allocate: the callable's
     *      copy and move constructors, the destructor of what a move leaves behind (MSVC's STL destroys it inside
     *      the move) and an allocation function or new_handler the registration calls do not use this token
     *      (`on_cancel`, `remove_on_cancel`, `cancel`) nor drop its last copy (3.3.0 broke there too). A registered
     *      callable's call and destructor may do all of that, also when the state's own destruction destroys it.
     * @note Awaiters that complete **normally** (without cancellation) should deregister via
     *       `remove_on_cancel(id)` in their teardown, otherwise a long-lived token accumulates
     *       dead callbacks without bound (e.g. a `co_await ctx.sleep(...)` loop on the actor scope).
     *       Fire-and-forget cleanup callbacks (that genuinely live for the token's lifetime) may
     *       ignore the returned id.
     */
    id_type
    on_cancel(std::function<void()> callback) const {
        if (!_state) // empty token never cancels — drop the callback.
            return 0;
        if (_state->cancelled) {
            callback();
            return 0;
        }
        // A free slot, or a new one. Never 0 (a generation starts at 1), and never the id of an earlier registration:
        // see remove_on_cancel.
        return register_callback(*_state, std::move(callback));
    }

    /**
     * @brief Register an embedded `cancel_hook`, O(1), no allocation.
     * @param hook  Node owned by the caller; `hook.fire` and `hook.ctx` must be set. Must not be
     *              linked already.
     * @return `true` if linked; `false` if the token is empty (never cancels — nothing to do) or
     *         already cancelled, in which case the hook was fired inline, exactly as `on_cancel`
     *         does for a callback. Unlink with `hook.unlink()` on normal completion.
     */
    bool
    link(cancel_hook &hook) const noexcept {
        if (!_state)
            return false;
        if (_state->cancelled) {
            hook.fire(hook.ctx);
            return false;
        }
        cancel_hook &head = _state->hooks;
        hook.prev         = &head;
        hook.next         = head.next;
        head.next->prev   = &hook;
        head.next         = &hook;
        return true;
    }

    /**
     * @brief Deregister a callback previously registered with `on_cancel`.
     * @param id The id returned by `on_cancel` (a `0` id is ignored).
     * @details Idempotent and O(1), whatever the number of callbacks registered on the token: the id names its slot,
     *          which must carry the id itself. The slot leaves the books, the callable is destroyed where it was
     *          registered -- its destructor may register, remove, cancel, copy or drop a token, this one included --,
     *          then the slot is freed under its next generation, retired after its last one, so an id is issued once
     *          in the token's life and a removed id never removes another registration. A no-op for a callback
     *          `cancel()` already ran. Same-thread only. Called from INSIDE `cancel()`'s walk (an awaiter torn down
     *          by an earlier callback deregistering itself) it destroys a callback the walk has not reached, which
     *          then never runs -- which is what lets an awaiter capture a bare `this` in its callback.
     */
    void
    remove_on_cancel(id_type id) const noexcept {
        if (_state && id)
            deregister_callback(*_state, id);
    }

private:
    // The two steps of `state`'s slots, defined at the end of this file: register_callback takes the first free slot
    // (or the next one) and builds the callable in it; deregister_callback destroys the id's callable where it is and
    // frees its slot under its next generation, or retires it after its last one.
    QB_GNU_ALWAYS_INLINE static id_type register_callback(state &s, std::function<void()> &&callback);
    QB_GNU_ALWAYS_INLINE static void    deregister_callback(state &s, id_type id) noexcept;
    // A slot's callable, run where it is, then destroyed there, also when it throws; the slot stays `none`.
    static void run_unregistered(callback_slots::slot &slot);
    static void destroy_state(state *s) noexcept;
    // `s` kept across the destructor a removal runs, which may drop the last token: no null check, the deletion out of
    // line.
    struct keep_alive {
        state &value;
        explicit keep_alive(state &s) noexcept
            : value(s) {
            ++s.refs;
        }
        keep_alive(const keep_alive &)            = delete;
        keep_alive &operator=(const keep_alive &) = delete;
        ~keep_alive() {
            if (--value.refs == 0)
                destroy_state(&value);
        }
    };

public:
    void
    throw_if_cancelled() const {
        if (_state && _state->cancelled)
            throw cancelled_error();
    }

    /**
     * @brief The shared state, for introspection (tests count `live_callbacks()`, the callbacks
     *        registered); `nullptr` for an empty token. Non-owning: valid for as long as
     *        some token copy holds the state.
     */
    [[nodiscard]] state *
    get_state() const noexcept {
        return _state;
    }
};

inline cancellation_token::state::~state() noexcept {
    cancellation_token::detach_state_hooks(this);
}

namespace detail {

inline cancellation_token
linked_child_token(const cancellation_token &parent) {
    using token                  = cancellation_token;
    token::state *const snapshot = parent._state;
    token::state_keep   keep(snapshot); // before allocation/new_handler can re-enter
    // No read of parent or its handle after this snapshot, including cold fallbacks.
    if (!snapshot)
        return token();
    if (snapshot->cancelled)
        return token::plain_cancelled();

    std::unique_ptr<token::child_state> child(new token::child_state);
    if (snapshot->cancelled) { // allocation may cancel/drop the original parent handle
        child.reset();
        return token::plain_cancelled();
    }
    // No user code, allocation or callbacks between this check and the splice.
    token::splice_internal(snapshot, child->parent_hook);
    token result(null_token);
    result._state = child.release();
    return result;
}

} // namespace detail

/**
 * @brief Awaiter that suspends until cancellation is requested
 *
 * **This is a wait, not a poll — the name is the trap.** `await_ready()` returns
 * `token.is_cancelled()`, so on a *live* token the awaiting coroutine parks and is only
 * resumed by `cancel()`; it then throws `cancelled_error`. On an already-cancelled token it
 * does not suspend and throws immediately. So `co_await check_cancelled(tok)` in the middle
 * of a function is not a checkpoint that falls through when nothing is wrong — it stops
 * there forever.
 *
 * That behaviour is what the awaiter is *for*: it is the cancellation branch of a race, and
 * every in-tree use is that shape.
 *
 * @code
 * // Correct: one branch of a race — whichever happens first wins.
 * // when_any() composes task<T>, not bare awaiters, and each branch must be a NAMED local
 * // of the enclosing frame: task's initial_suspend is suspend_always, so a body starts on a
 * // later run_ready(), by which point a temporary closure is already gone.
 * auto wait_op   = [&ev]()   -> task<void> { co_await ev.wait(); };
 * auto cancel_op = [token]() -> task<void> { co_await check_cancelled(token); };
 * auto result = co_await when_any(wait_op(), cancel_op());   // result.index == 1 on cancel
 *
 * // Correct: a loop checkpoint that yields AND observes cancellation.
 * while (more()) { co_await yield_or_cancel(token); step(); }
 *
 * // Correct: a non-suspending poll, when you only want to bail out.
 * token.throw_if_cancelled();
 *
 * // WRONG: parks until cancelled instead of falling through.
 * co_await check_cancelled(token);
 * do_more_work();                    // unreachable while the token is live
 * @endcode
 *
 * @see yield_or_cancel   — yields to the scheduler and checks on resume (the loop checkpoint)
 * @see cancellation_token::throw_if_cancelled — the synchronous, non-suspending poll
 */
struct cancellation_awaiter {
    static constexpr char const *qb_suspension_kind = "cancellation"; ///< suspension tracking (coroutine/tracking.h)

    cancellation_token      token;
    std::coroutine_handle<> _handle;
    // An embedded hook, linked by its address: no `std::function`, no allocation, O(1) both ways. No liveness flag:
    // the destructor unlinks it and `cancel()` detaches a hook before firing it, so it never fires once this awaiter
    // is gone, even when the teardown happens INSIDE `cancel()` (a when_any loser reclaimed by an earlier hook).
    cancellation_token::cancel_hook _hook{&on_token_cancelled, this}; ///< linked while suspended, unlinked on teardown.

    // Explicit constructor: the deleted copy below (a user-declared constructor) makes this type a
    // non-aggregate, so the brace-init in check_cancelled() needs a constructor.
    cancellation_awaiter(cancellation_token t, std::coroutine_handle<> h)
        : token(std::move(t))
        , _handle(h) {}

    [[nodiscard]] bool
    await_ready() const {
        return token.is_cancelled();
    }

    void
    await_suspend(std::coroutine_handle<> h) {
        ::qb::io::async::detail::track_suspension(h.address(), qb_suspension_kind);
        _handle = h;
        (void) token.link(_hook);
    }

    void
    await_resume() {
        token.throw_if_cancelled();
    }

    // Neither copyable nor movable (Huly QB-1000): its destructor removes the registration the live wait holds, so a
    // copy destroyed first left the live wait with no hook. check_cancelled() returns a prvalue.
    static void on_token_cancelled(void *self) noexcept; ///< `cancel()` fired the hook: queue the coroutine.
    cancellation_awaiter(const cancellation_awaiter &)            = delete;
    cancellation_awaiter(cancellation_awaiter &&)                 = delete;
    cancellation_awaiter &operator=(const cancellation_awaiter &) = delete;
    cancellation_awaiter &operator=(cancellation_awaiter &&)      = delete;

    ~cancellation_awaiter() {
        // Unlink so a normally-completed wait leaves nothing on a long-lived token, and so a hook
        // still linked on the token can never touch a freed frame.
        _hook.unlink();
    }
};

/**
 * @brief Create awaiter that checks/waits for cancellation
 * @param token The cancellation token to check
 * @return Awaiter that throws cancelled_error when cancelled
 * @ingroup Coroutine
 */
inline cancellation_awaiter
check_cancelled(const cancellation_token &token) {
    return cancellation_awaiter{token, std::coroutine_handle<>{}};
}

/**
 * @brief Awaiter that yields control back to scheduler
 * Checks cancellation each time it resumes
 *
 * Single-thread: enqueues the current handle at the end of the ready queue
 * without allocating an intermediate coroutine.
 */
struct yield_awaiter {
    static constexpr char const *qb_suspension_kind = "yield"; ///< suspension tracking (coroutine/tracking.h)

    cancellation_token token;

    [[nodiscard]] bool
    await_ready() const {
        return false;
    }

    void
    await_suspend(std::coroutine_handle<> h) {
        ::qb::io::async::detail::track_suspension(h.address(), qb_suspension_kind);
        enqueue_for_later_via_current(h);
    }

    void
    await_resume() {
        token.throw_if_cancelled();
    }
};

/**
 * @brief Yield control and check cancellation
 * @param token Cancellation token to check
 * @return Awaiter that yields and throws if cancelled
 * @ingroup Coroutine
 */
inline yield_awaiter
yield_or_cancel(const cancellation_token &token) {
    return yield_awaiter{token};
}

/**
 * @brief Wrapper for cancellable operations with automatic cleanup
 * @tparam T Return type of the wrapped task
 *
 * Stores the inner task and shared state in a shared_ptr so that the spawned
 * task_runner coroutine (a static function) can safely access it even after the
 * outer coroutine resumes via cancellation and the awaiter is destroyed.
 * Never use a [this] or [&] lambda as a coroutine body — the compiler stores
 * a pointer to the local lambda, not a copy, causing dangling access on resume.
 */
template <typename T>
class cancellable_operation {
    struct shared_state {
        task<T>                 inner_task;
        std::optional<T>        result;
        std::exception_ptr      error;            ///< inner task exception, propagated on resume
        bool                    task_done{false}; // single-thread: no atomic needed
        std::coroutine_handle<> continuation;
        // The detached task_runner driving inner_task. On early cancel we tear it
        // down through this handle (then drop inner_task) so both frames + the
        // inner op's watcher are reclaimed immediately instead of lingering.
        std::coroutine_handle<> runner_handle{};

        explicit shared_state(task<T> &&t)
            : inner_task(std::move(t)) {}
    };

    std::shared_ptr<shared_state> _shared;
    cancellation_token            _token;
    bool                          _throw_on_cancel;

public:
    cancellable_operation(task<T> &&t, cancellation_token token, bool throw_on_cancel = true)
        : _shared(std::make_shared<shared_state>(std::move(t)))
        , _token(std::move(token))
        , _throw_on_cancel(throw_on_cancel) {}

    struct awaiter {
        static constexpr char const *qb_suspension_kind = "cancellable"; ///< suspension tracking (coroutine/tracking.h)

        std::shared_ptr<shared_state>   state;
        cancellation_token              token;
        bool                            throw_on_cancel;
        cancellation_token::cancel_hook _hook{&on_token_cancelled, this}; ///< linked while suspended, if throw_on_cancel

        // The deleted copy below makes this a non-aggregate → provide the ctor the
        // brace-init in operator co_await() relies on.
        awaiter(std::shared_ptr<shared_state> s, cancellation_token t, bool toc)
            : state(std::move(s))
            , token(std::move(t))
            , throw_on_cancel(toc) {}

        // Neither copyable nor movable (Huly QB-1000): see cancellation_awaiter; its destructor also tears down the
        // runner of an operation still in flight.
        awaiter(const awaiter &)            = delete;
        awaiter(awaiter &&)                 = delete;
        awaiter &operator=(const awaiter &) = delete;
        awaiter &operator=(awaiter &&)      = delete;

        ~awaiter() {
            // Unlink the cancel hook on normal completion so a long-lived token keeps nothing
            // of a cancellable() wrap once it is gone.
            _hook.unlink();
            // Destroyed while the inner op is still in flight (e.g. a when_any/race loser reclaim
            // with no cancel): the detached task_runner still holds `state` and would later
            // schedule_via_current(state->continuation) on our freed frame. Tear it down and null
            // the continuation so nothing resumes a dead frame. This mirrors the cancel hook's
            // teardown; the task_done guard makes it a no-op on normal completion / after a cancel.
            if (state && !state->task_done) {
                state->task_done    = true;
                state->continuation = {};
                // Destroy the runner FIRST (inner_task's continuation_ points at the runner frame),
                // scrub the inner frame from the scheduler queues, then drop the inner task — exact
                // order of the cancel hook.
                if (state->runner_handle)
                    detail::cleanup_cancel_spawned(std::exchange(state->runner_handle, {}));
                if (auto ih = state->inner_task.handle())
                    detail::cleanup_forget(ih);
                state->inner_task = task<T>{};
            }
        }

        [[nodiscard]] bool
        await_ready() const {
            return token.is_cancelled() && throw_on_cancel;
        }

        void
        await_suspend(std::coroutine_handle<> h) {
            ::qb::io::async::detail::track_suspension(h.address(), qb_suspension_kind);
            state->continuation  = h;
            state->runner_handle = coro_scheduler().spawn_tracked(task_runner({state, state->runner_handle}));
            if (throw_on_cancel) // the cancel wake-up goes through on_token_cancelled
                (void) token.link(_hook);
        }

        // `cancel()` fired the hook. The shared_state is copied (it outlives the awaiter), never a bare handle,
        // and its task_done guard keeps a wake-up from double-resuming after the task_runner path completed.
        static void
        on_token_cancelled(void *self) noexcept {
            const auto s = static_cast<awaiter *>(self)->state;
            if (!s->task_done) {
                s->task_done = true;
                // Neither the runner nor the inner task will ever deliver now.
                // Tear them down so both frames + the inner op's watcher are
                // reclaimed immediately instead of lingering for the inner
                // op's full duration. Order matters: destroy the runner FIRST
                // (so inner_task's continuation_ — which points at the runner
                // frame — can never be used), THEN drop the inner task frame.
                if (s->runner_handle)
                    detail::cleanup_cancel_spawned(std::exchange(s->runner_handle, {}));
                // Scrub the inner frame from the scheduler queues before its
                // task<T> owner frees it: if the inner op's own watcher fired in
                // this same tick it is already queued, and destroying it via the
                // dtor would leave a dangling handle for run_ready() to pop (UAF).
                if (auto ih = s->inner_task.handle())
                    detail::cleanup_forget(ih);
                s->inner_task = task<T>{};
                if (s->continuation)
                    schedule_via_current(s->continuation);
            }
        }

        T
        await_resume() {
            // Cancellation takes priority: if the caller asked for throwing
            // cancellation and a cancel signal raced with completion, we
            // honor the cancellation contract.
            if (token.is_cancelled() && throw_on_cancel) {
                throw cancelled_error();
            }
            // Propagate inner-task exceptions. The previous
            // version silently discarded them and returned `T{}` — data
            // corruption for every non-void return type.
            if (state->error) {
                std::rethrow_exception(state->error);
            }
            if (state->result)
                return std::move(*state->result);
            // No result, no error, not cancelled → the inner task completed
            // by returning a value that was not transferred. This should
            // never happen in practice; fail loudly rather than silently.
            throw std::logic_error("cancellable_operation: inner task completed without "
                                   "delivering a value or an exception");
        }

    private:
        static task<void>
        task_runner(detail::spawned_state<shared_state> state) {
            try {
                state->result.emplace(co_await state->inner_task);
            } catch (...) {
                state->error = std::current_exception();
            }
            if (!state->task_done) {
                state->task_done = true;
                if (state->continuation)
                    schedule_via_current(state->continuation);
            }
        }
    };

    awaiter
    operator co_await() {
        return awaiter{_shared, _token, _throw_on_cancel};
    }
};

// Specialization for void
template <>
class cancellable_operation<void> {
    struct shared_state {
        task<void>              inner_task;
        std::exception_ptr      error;            ///< inner task exception, propagated on resume
        bool                    task_done{false}; // single-thread
        std::coroutine_handle<> continuation;
        // See the non-void specialization: the detached task_runner driving
        // inner_task, torn down (with inner_task) on early cancel.
        std::coroutine_handle<> runner_handle{};

        explicit shared_state(task<void> &&t)
            : inner_task(std::move(t)) {}
    };

    std::shared_ptr<shared_state> _shared;
    cancellation_token            _token;
    bool                          _throw_on_cancel;

public:
    cancellable_operation(task<void> &&t, cancellation_token token, bool throw_on_cancel = true)
        : _shared(std::make_shared<shared_state>(std::move(t)))
        , _token(std::move(token))
        , _throw_on_cancel(throw_on_cancel) {}

    struct awaiter {
        static constexpr char const *qb_suspension_kind = "cancellable"; ///< suspension tracking (coroutine/tracking.h)

        std::shared_ptr<shared_state>   state;
        cancellation_token              token;
        bool                            throw_on_cancel;
        cancellation_token::cancel_hook _hook{&on_token_cancelled, this}; ///< linked while suspended, if throw_on_cancel

        awaiter(std::shared_ptr<shared_state> s, cancellation_token t, bool toc)
            : state(std::move(s))
            , token(std::move(t))
            , throw_on_cancel(toc) {}

        // Neither copyable nor movable (Huly QB-1000): see cancellation_awaiter; its destructor also tears down the
        // runner of an operation still in flight.
        awaiter(const awaiter &)            = delete;
        awaiter(awaiter &&)                 = delete;
        awaiter &operator=(const awaiter &) = delete;
        awaiter &operator=(awaiter &&)      = delete;

        ~awaiter() {
            _hook.unlink();
            // Destroyed while the inner op is still in flight (when_any/race loser reclaim, no
            // cancel): tear down the detached runner + inner task and null the continuation so the
            // runner's late completion cannot resume our freed frame. See the non-void overload.
            if (state && !state->task_done) {
                state->task_done    = true;
                state->continuation = {};
                if (state->runner_handle)
                    detail::cleanup_cancel_spawned(std::exchange(state->runner_handle, {}));
                if (auto ih = state->inner_task.handle())
                    detail::cleanup_forget(ih);
                state->inner_task = task<void>{};
            }
        }

        [[nodiscard]] bool
        await_ready() const {
            return token.is_cancelled() && throw_on_cancel;
        }

        void
        await_suspend(std::coroutine_handle<> h) {
            ::qb::io::async::detail::track_suspension(h.address(), qb_suspension_kind);
            state->continuation  = h;
            state->runner_handle = coro_scheduler().spawn_tracked(task_runner({state, state->runner_handle}));
            if (throw_on_cancel) // the cancel wake-up goes through on_token_cancelled
                (void) token.link(_hook);
        }

        // See the non-void specialization: the task_done guard keeps a wake-up from double-resuming, and the detached
        // runner + inner task are torn down so neither frame lingers past cancellation.
        static void
        on_token_cancelled(void *self) noexcept {
            const auto s = static_cast<awaiter *>(self)->state;
            if (!s->task_done) {
                s->task_done = true;
                if (s->runner_handle)
                    detail::cleanup_cancel_spawned(std::exchange(s->runner_handle, {}));
                // Scrub the inner frame from the scheduler queues before its
                // task<void> owner frees it (same-tick watcher-fired UAF guard;
                // see the non-void specialization).
                if (auto ih = s->inner_task.handle())
                    detail::cleanup_forget(ih);
                s->inner_task = task<void>{};
                if (s->continuation)
                    schedule_via_current(s->continuation);
            }
        }

        void
        await_resume() {
            if (token.is_cancelled() && throw_on_cancel)
                throw cancelled_error();
            // Propagate inner-task exceptions (void overload).
            if (state->error) {
                std::rethrow_exception(state->error);
            }
        }

    private:
        static task<void>
        task_runner(detail::spawned_state<shared_state> state) {
            try {
                co_await state->inner_task;
            } catch (...) {
                state->error = std::current_exception();
            }
            if (!state->task_done) {
                state->task_done = true;
                if (state->continuation)
                    schedule_via_current(state->continuation);
            }
        }
    };

    awaiter
    operator co_await() {
        return awaiter{_shared, _token, _throw_on_cancel};
    }
};

/**
 * @brief Wrap a task with cancellation support
 * @param task Task to wrap
 * @param token Cancellation token
 * @param throw_on_cancel Whether to throw on cancellation
 * @return Cancellable operation wrapper
 * @ingroup Coroutine
 *
 * @warning The wrapped @p task must NOT cancel its OWN controlling @p token synchronously from
 *          within its own body (directly, or via a linked/child token, or by killing the actor
 *          whose scope owns this token). Cancellation is delivered as a cancel hook (`link()`) that
 *          eagerly tears the inner frame down; if that hook fires while the inner task is the
 *          frame currently executing on the stack, it would destroy a running coroutine.
 *          Cancellation is meant to be driven from OUTSIDE the operation (a coordinator, an actor
 *          lifecycle kill, a sibling branch) — which is how every framework path uses it. A proper
 *          fix for self-cancellation needs scheduler running-frame tracking; see [[qb-io-async-callback-noexcept-footguns]].
 */
template <typename T>
auto
make_cancellable(task<T> &&task, cancellation_token token, bool throw_on_cancel = true) {
    return cancellable_operation<T>(std::move(task), std::move(token), throw_on_cancel);
}

/**
 * @brief Awaiter for sleep with immediate wake on cancellation
 *
 * Registers the coroutine handle with the token so that cancel() schedules
 * it immediately instead of polling every 10ms.
 */
/**
 * @brief Awaiter for sleep with immediate wake on cancellation.
 *
 * Uses a shared_ptr<sleep_state> and a static free function (not a lambda) for the
 * timer coroutine, so the coroutine frame captures its arguments by value as function
 * parameters — not via a lambda closure that could dangle when await_suspend returns.
 */
struct cancellable_sleep_awaiter {
    static constexpr char const *qb_suspension_kind = "sleep"; ///< suspension tracking (coroutine/tracking.h)

    // Plain bool: single-thread cooperative — the on_cancel callback and the
    // timer_task coroutine run on the same thread and never concurrently.
    struct sleep_state {
        bool                    resumed{false};
        std::coroutine_handle<> handle;
        // The detached timer_task driving the sleep. On early cancel we tear it
        // down through this handle so its frame + ev_timer are reclaimed now
        // instead of lingering parked on the full original duration.
        std::coroutine_handle<> timer_handle{};
    };

    qb::duration                    duration;
    cancellation_token              token;
    cancellation_token::cancel_hook _hook{&on_token_cancelled, this}; ///< linked while suspended
    std::shared_ptr<sleep_state>    state;                            ///< shared with the cancel hook + the detached timer_task

    // The deleted copy below → non-aggregate; provide the ctor cancellable_sleep() uses.
    cancellable_sleep_awaiter(qb::duration d, cancellation_token t)
        : duration(d)
        , token(std::move(t)) {}

    // Neither copyable nor movable (Huly QB-1000): see cancellation_awaiter; its destructor also resolves the shared
    // state and reclaims the sleep's timer.
    cancellable_sleep_awaiter(const cancellable_sleep_awaiter &)            = delete;
    cancellable_sleep_awaiter(cancellable_sleep_awaiter &&)                 = delete;
    cancellable_sleep_awaiter &operator=(const cancellable_sleep_awaiter &) = delete;
    cancellable_sleep_awaiter &operator=(cancellable_sleep_awaiter &&)      = delete;

    ~cancellable_sleep_awaiter() {
        // Without this, a `co_await ctx.sleep(...)` loop on the long-lived actor scope token
        // accumulated one dead registration per iteration (the original unbounded-growth bug).
        _hook.unlink();
        // Mark the shared state resolved BEFORE reclaiming the timer, so nothing that still
        // holds the state (the detached timer_task) wakes our freed frame. Mirrors
        // cancellable_operation::awaiter's `task_done = true`.
        if (state)
            state->resumed = true;
        // Destroyed while still parked (the awaiter unwound mid-sleep — e.g. a when_any/race loser
        // reclaim, where this branch loses): the detached timer_task still holds `state` and would
        // later schedule_via_current(state->handle) on our freed frame. Tear it down. Mirrors
        // with_deadline_timeout_awaiter; cancel_spawned is a no-op once the timer already fired
        // (timer_task clears timer_handle then, so a reused address is never mistakenly reclaimed).
        if (state && state->timer_handle)
            detail::cleanup_cancel_spawned(std::exchange(state->timer_handle, {}));
    }

    [[nodiscard]] bool
    await_ready() const {
        return token.is_cancelled();
    }

    void
    await_suspend(std::coroutine_handle<> h) {
        ::qb::io::async::detail::track_suspension(h.address(), qb_suspension_kind);
        // Member (not a local) so the destructor can reclaim the detached timer on a
        // destroy-while-parked teardown — the awaiter keeps its own ref to the shared state.
        state         = std::make_shared<sleep_state>();
        state->handle = h;
        // Linked by its address (this awaiter is neither copied nor moved): `cancel()` fires on_token_cancelled,
        // which wakes the coroutine at once and reclaims the timer.
        (void) token.link(_hook);
        state->timer_handle = coro_scheduler().spawn_tracked(timer_task(duration, {state, state->timer_handle}));
    }

    void
    await_resume() {
        token.throw_if_cancelled();
    }

private:
    static void
    on_token_cancelled(void *self) noexcept {
        const auto s = static_cast<cancellable_sleep_awaiter *>(self)->state; // a copy: it outlives the awaiter
        if (!s->resumed) {
            s->resumed = true;
            // Reclaim the detached timer_task NOW rather than letting it stay
            // parked on the (e.g. multi-second) original sleep — otherwise its
            // frame leaks until the timer fires, or for the rest of the thread's
            // life on a core whose listener is never torn down (Main::start(false)).
            if (s->timer_handle)
                detail::cleanup_cancel_spawned(std::exchange(s->timer_handle, {}));
            schedule_via_current(s->handle);
        }
    }

    // Static function: d and s are VALUE parameters stored in the coroutine frame.
    // Never use a lambda here — the compiler may store a pointer to the local lambda
    // object rather than a copy, causing a dangling reference after await_suspend returns.
    static task<void>
    timer_task(qb::duration d, detail::spawned_state<sleep_state> s) {
        co_await sleep(d);
        // The timer has fired: its frame self-reclaims at final_suspend, so clear the tracked
        // handle. A stale handle here would let a later dtor/cancel cancel_spawned() an unrelated
        // frame that reused the address (mirrors deadline_timer_task).
        s->timer_handle = {};
        if (!s->resumed) {
            s->resumed = true;
            schedule_via_current(s->handle);
        }
    }
};

/**
 * @brief Sleep that can be cancelled; wakes immediately when token is cancelled
 * @param duration Sleep duration
 * @param token Cancellation token
 * @return Task that completes after duration or when cancelled
 * @ingroup Coroutine
 */
inline task<void>
cancellable_sleep(qb::duration duration, cancellation_token token) {
    co_await cancellable_sleep_awaiter{duration, std::move(token)};
}

namespace detail {
struct with_deadline_timeout_state {
    bool                    completed{false}; // single-thread
    int                     result{0};
    std::coroutine_handle<> handle;
    // The detached deadline_timer_task driving the timeout sleep. Torn down the
    // instant this branch is resolved by another path — a cancel, or (the common
    // case) the operation winning the `when_any` race, which destroys this awaiter's
    // frame and runs the dtor below. Without this the timer stays parked on the full
    // remaining-until-deadline sleep, leaking its frame + ev_timer (and on a core whose
    // listener is never torn down, for the rest of the thread's life).
    std::coroutine_handle<> timer_handle{};
};

struct with_deadline_timeout_awaiter {
    static constexpr char const *qb_suspension_kind = "deadline"; ///< suspension tracking (coroutine/tracking.h)

    std::shared_ptr<with_deadline_timeout_state> state;
    std::chrono::steady_clock::time_point        deadline;
    cancellation_token                           token;
    cancellation_token::cancel_hook              _hook{&on_token_cancelled, this}; ///< linked while suspended

    with_deadline_timeout_awaiter(std::shared_ptr<with_deadline_timeout_state> s, std::chrono::steady_clock::time_point dl,
                                  cancellation_token t)
        : state(std::move(s))
        , deadline(dl)
        , token(std::move(t)) {}

    // Neither copyable nor movable (Huly QB-1000): see cancellation_awaiter; its destructor also completes the shared
    // state and reclaims the deadline timer.
    with_deadline_timeout_awaiter(const with_deadline_timeout_awaiter &)            = delete;
    with_deadline_timeout_awaiter(with_deadline_timeout_awaiter &&)                 = delete;
    with_deadline_timeout_awaiter &operator=(const with_deadline_timeout_awaiter &) = delete;
    with_deadline_timeout_awaiter &operator=(with_deadline_timeout_awaiter &&)      = delete;

    ~with_deadline_timeout_awaiter() {
        _hook.unlink();
        // Mark the shared state completed BEFORE reclaiming the timer, so the detached
        // deadline_timer_task never wakes the freed frame. Mirrors `task_done = true`.
        if (state)
            state->completed = true;
        // Reclaim the detached deadline timer if it is still parked. This fires when the
        // operation branch wins the when_any race: `when_any` destroys this (losing) branch
        // frame, which runs this dtor while the timer is still sleeping. cancel_spawned is a
        // no-op once the timer has fired (its frame is no longer owned and timer_handle was
        // cleared in deadline_timer_task), so the normal timeout/cancel paths are unaffected.
        if (state && state->timer_handle)
            detail::cleanup_cancel_spawned(std::exchange(state->timer_handle, {}));
    }

    [[nodiscard]] bool
    await_ready() const {
        if (token.is_cancelled()) {
            state->result    = 1;
            state->completed = true;
            return true;
        }
        return false;
    }

    void
    await_suspend(std::coroutine_handle<> h) {
        ::qb::io::async::detail::track_suspension(h.address(), qb_suspension_kind);
        state->handle = h;
        (void) token.link(_hook);

        auto now       = std::chrono::steady_clock::now();
        auto remaining = std::chrono::duration_cast<qb::duration>(deadline - now);
        if (remaining.count() <= 0) {
            if (!state->completed) {
                state->completed = true;
                state->result    = 0;
                schedule_via_current(h);
            }
            return;
        }

        // spawn_tracked (not spawn) so the dtor / cancel hook can reclaim the detached
        // timer the instant another path resolves this branch.
        state->timer_handle = coro_scheduler().spawn_tracked(deadline_timer_task({state, state->timer_handle}, remaining));
    }

    int
    await_resume() const {
        return state->result;
    }

private:
    static void
    on_token_cancelled(void *self) noexcept {
        const auto s = static_cast<with_deadline_timeout_awaiter *>(self)->state; // a copy: it outlives the awaiter
        if (!s->completed) {
            s->completed = true;
            s->result    = 1;
            // Cancel resolved the wait: tear the detached timer down now rather than
            // leaving it parked on the full remaining-until-deadline sleep.
            if (s->timer_handle)
                detail::cleanup_cancel_spawned(std::exchange(s->timer_handle, {}));
            schedule_via_current(s->handle);
        }
    }

    static task<void>
    deadline_timer_task(detail::spawned_state<with_deadline_timeout_state> s, qb::duration remaining) {
        co_await sleep(remaining);
        // The timer has fired: its frame self-reclaims at final_suspend, so clear the
        // tracked handle. A stale handle here would let a later dtor/cancel cancel_spawned()
        // an unrelated frame that reused the address.
        s->timer_handle = {};
        if (!s->completed) {
            s->completed = true;
            s->result    = 0;
            schedule_via_current(s->handle);
        }
    }
};

// Free function: s, dl, tok are VALUE parameters in the coroutine frame.
// Must NOT be a lambda defined inside with_deadline — the lambda would be a
// local variable in with_deadline's frame and the compiler may store only a
// pointer to it in the spawned coroutine frame. If with_deadline's frame is
// destroyed first (e.g. after throwing timeout_error), that pointer dangles.
inline task<int>
with_deadline_run_timeout(std::shared_ptr<with_deadline_timeout_state> s, std::chrono::steady_clock::time_point dl, cancellation_token tok) {
    co_return co_await with_deadline_timeout_awaiter{std::move(s), dl, std::move(tok)};
}

// The operation is a value parameter of this coroutine: it is moved into the
// frame when the coroutine is created, before initial_suspend. The public
// with_deadline() factory below must remain an ordinary function so a caller
// can store its result after passing a temporary task.
template <typename T>
task<T>
with_deadline_owned(task<T> operation, std::chrono::steady_clock::time_point deadline, cancellation_token token) {
    // Early short-circuit: if the deadline is already in the past when we
    // resume, the contract is already violated — no point running the
    // operation. Checking the absolute point here (rather than turning it
    // into a duration at factory call) also covers a wrapper stored past its
    // deadline. The rule below
    // is strictly about not reclassifying a *winning* operation after the
    // race has already been resolved; this pre-check runs *before* the
    // race and has a different intent.
    if (std::chrono::steady_clock::now() >= deadline) {
        throw timeout_error();
    }

    auto state = std::make_shared<with_deadline_timeout_state>();

    // Use a free function (not a lambda) to avoid the dangling-lambda-pointer bug:
    // if we used a local lambda here, this frame might be destroyed
    // (after throwing timeout_error) while the spawned timeout coroutine still
    // holds a pointer to that local lambda object.
    auto res = co_await when_any(std::move(operation), with_deadline_run_timeout(state, deadline, std::move(token)));

    // The operation branch **won** the race — that is
    // authoritative. Do not second-guess it against wall-clock time here:
    // the old code could reclassify a completed result as a timeout under
    // load or at the millisecond boundary, silently discarding a valid
    // value. `when_any` already guarantees that the loser is irrelevant.
    if (res.index == 0) {
        // `get<void>()` would be ill-formed (`std::any_cast<void>`): a void operation has
        // nothing to unwrap, only a possible exception to re-surface.
        if constexpr (std::is_void_v<T>) {
            res.rethrow_if_exception();
            co_return;
        } else {
            co_return res.template get<T>();
        }
    }
    if (res.template get<int>() == 1) {
        throw cancelled_error();
    }
    throw timeout_error();
}

} // namespace detail

/**
 * @brief Helper to run operation with deadline
 *
 * Single sleep until deadline (no 10ms polling). Cancel wakes immediately via token callback.
 * Takes ownership of operation at the call, before the returned task first resumes.
 *
 * @param operation Task to run
 * @param deadline Max time point
 * @param token Cancellation token (optional; without one, the empty token, which never cancels and allocates nothing)
 * @return Result or throws timeout_error / cancelled_error
 * @ingroup Coroutine
 */
template <typename T>
task<T>
with_deadline(task<T> &&operation, std::chrono::steady_clock::time_point deadline, cancellation_token token = cancellation_token{null_token}) {
    return detail::with_deadline_owned(std::move(operation), deadline, std::move(token));
}

// `cancel()` fired the hook of a `check_cancelled()` wait: queue its coroutine, which resumes into `cancelled_error`.
inline void
cancellation_awaiter::on_token_cancelled(void *self) noexcept {
    schedule_via_current(static_cast<cancellation_awaiter *>(self)->_handle);
}

inline cancellation_token::callback_slots::slot &
cancellation_token::callback_slots::at(std::uint32_t index) const noexcept {
    if (index == 0) [[likely]]
        return _first->zero;
    const auto top = static_cast<std::uint32_t>(31 - std::countl_zero(index)); // segment top + 1 starts at 2^top
    return _first->later[top][index - (std::uint32_t{1} << top)];
}

// The slot at `index`, the first one never taken (past slot 0): its segment is allocated when `index` starts it. Out of
// line: once per segment. Throws with nothing changed.
QB_NOINLINE inline cancellation_token::callback_slots::slot &
cancellation_token::callback_slots::grow(std::uint32_t index) {
    if (index == 1) { // the small table, segment 1 in it, its other entries null until their segments come
        auto *const table  = new small_table;
        table->segments[0] = &table->one;
        std::fill(table->segments + 1, table->segments + 4, nullptr);
        _first->later = table->segments;
        return table->one;
    }
    if (index >= free_bit) // an index stays below the free bit: 2^31 slots at most
        throw std::length_error("cancellation_token: too many callbacks");
    const auto top = static_cast<std::uint32_t>(31 - std::countl_zero(index));
    if (index == 16) { // the large table takes over, segment 5 in it
        auto *const table = new large_table;
        std::copy_n(_first->later, 4, table->segments);
        table->segments[4] = table->five;
        std::fill(table->segments + 5, table->segments + 31, nullptr);
        _first->later = table->segments;
        return table->five[0];
    }
    slot *&segment = _first->later[top];
    if (index == std::uint32_t{1} << top) // the first slot of its segment
        segment = new slot[std::size_t{1} << top];
    return segment[index - (std::uint32_t{1} << top)];
}

QB_NOINLINE inline void
cancellation_token::callback_slots::release() noexcept {
    for_each_taken([](slot &s) { // none once cancel() has run them all
        if (registered(s))
            std::launder(reinterpret_cast<std::function<void()> *>(s.callable))->~function();
    });
    if (slot **const segments = _first->later) {
        // The segments allocated, in order until a null entry, then the tables: segments 1 and 5 are in them.
        small_table *const small    = small_of(segments);
        const bool         is_large = segments != small->segments;
        for (std::uint32_t top = 1; top < (is_large ? 31u : 4u) && segments[top]; ++top)
            if (top != 4)
                delete[] segments[top];
        if (is_large)
            delete reinterpret_cast<large_table *>(segments); // `segments` is its first member
        delete small;
    }
    delete _first;
}

inline std::size_t
cancellation_token::callback_slots::size() const noexcept {
    std::size_t live = 0;
    for_each_taken([&live](const slot &s) { live += registered(s) ? 1 : 0; });
    return live;
}

inline std::size_t
cancellation_token::state::live_callbacks() const noexcept {
    return callbacks.size();
}

// The last token copy dropped by the destructor a removal ran: the state goes once the removal is done with it.
QB_NOINLINE QB_COLD inline void
cancellation_token::destroy_state(state *s) noexcept {
    if (s->_child_links)
        delete static_cast<child_state *>(s);
    else
        delete s;
}

inline void
cancellation_token::run_unregistered(callback_slots::slot &slot) {
    struct destroy_after {
        std::function<void()> *callable;
        ~destroy_after() {
            callable->~function();
        }
    } const guard{std::launder(reinterpret_cast<std::function<void()> *>(slot.callable))};
    slot.word = callback_slots::none;
    (*guard.callable)();
}

// `on_cancel` on a live token: the first free slot takes the callback under its generation, or the slot after the last
// taken, generation 1. The slot is reserved -- on no list, its word not an id -- while the callable is moved into it,
// then published under its id: that move may run the callable's copy or move constructor (libc++ copies a small one,
// MSVC's STL moves it and destroys what it moved from), which on_cancel's @pre keeps off this token. No scan; an
// allocation only when a new segment is reached.
inline cancellation_token::id_type
cancellation_token::register_callback(state &s, std::function<void()> &&callback) {
    callback_slots       &slots = s.callbacks;
    callback_slots::slot *slot  = slots._free;
    if (slot) {
        std::memcpy(&slots._free, slot->callable, sizeof slots._free); // reserved: its word stays free, on no list
    } else {
        const std::uint32_t at = slots._taken;
        if (at == 0) { // the first registration: slot 0 (may throw, nothing changed)
            slots._first        = new callback_slots::first_block;
            slots._first->later = nullptr;
            slot                = &slots._first->zero;
        } else { // inside a segment already there, or the first of a new one: may throw, nothing changed
            slot = (at & (at - 1)) != 0 ? &slots.at(at) : &slots.grow(at);
        }
        slots._taken = at + 1;
        slot->word   = (std::uint64_t{1} << 32) | callback_slots::free_bit | at; // reserved alike
    }
    ::new (static_cast<void *>(slot->callable)) std::function<void()>(std::move(callback)); // see on_cancel's @pre
    const id_type id = slot->word ^ callback_slots::free_bit;
    slot->word       = id;
    s.next_id        = id;
    return id;
}

// `remove_on_cancel` on a live token: the id names its slot, which must carry the id itself -- a free or reserved slot's
// word has the free bit, a retired or run one is `none`, a reused one carries a later generation -- so a removed, run
// or never-issued id finds nothing. The slot leaves the books first: its word becomes the free word of its next
// generation (or `none`, retired after its last one), which no lookup matches and `cancel()` passes, while it is on no
// list yet, so no registration takes it. The callable is destroyed where it is -- its destructor may use this token as
// any code may, kept alive across it -- and only then does the slot go on the free list.
inline void
cancellation_token::deregister_callback(state &s, id_type id) noexcept {
    callback_slots &slots = s.callbacks;
    const auto      at    = static_cast<std::uint32_t>(id);
    if (at >= slots._taken)
        return;
    callback_slots::slot &slot = slots.at(at);
    if (slot.word != id)
        return;
    const bool reuse = id < (id_type{~std::uint32_t{0}} << 32); // a later generation is left
    slot.word        = reuse ? (id + (id_type{1} << 32)) | callback_slots::free_bit : callback_slots::none;
    const keep_alive keep{s}; // the destructor may drop the last token
    std::launder(reinterpret_cast<std::function<void()> *>(slot.callable))->~function();
    if (reuse) { // on the free list only now; retired after its last generation, so no id comes back
        std::memcpy(slot.callable, &slots._free, sizeof slots._free);
        slots._free = &slot;
    }
}

} // namespace qb::io::async

#endif // QB_IO_ASYNC_COROUTINE_CANCELLATION_H
