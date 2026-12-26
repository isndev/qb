/**
 * @file qb/core/patterns/discovery.h
 * @brief Coroutine actor discovery & liveness: `qb::ping` and `qb::require`.
 *
 * Modern, awaitable replacement for the legacy fire-and-forget `Actor::require<...>()` +
 * `on(RequireEvent&)` + `is<T>()` dance. Built on the kernel `PingEvent`/`RequireEvent` (which now
 * carry an echoed `correlation_id`):
 *   - `co_await qb::ping(ctx, target, timeout)` → `bool` — targeted liveness probe.
 *   - `co_await qb::require<T>(ctx, timeout)` → `std::vector<ActorId>` — discover live actors of a
 *     type within a time window.
 * Replies are routed automatically by `Actor`'s default `on(RequireEvent&)` (which calls
 * `resolve_require`) — no boilerplate; override `on(RequireEvent&)` only for the legacy `is<T>()`
 * dance. Core-local (single thread); cancel-on-kill.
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
 * @ingroup Patterns
 */

#ifndef QB_CORE_PATTERNS_DISCOVERY_H
#define QB_CORE_PATTERNS_DISCOVERY_H

#include <chrono>
#include <cstdint>
#include <exception>
#include <memory>
#include <utility>
#include <vector>
#include <qb/core/Actor.h>
#include <qb/io/async/coroutine.h> // cancellation_token / schedule_via_current
// Actor.h declares Actor::push<E>/CoroContext::push_to<E> and defines neither; the bodies are
// at the tail of VirtualCore.h (they were Actor.tpp through 2.6.0). This header INSTANTIATES
// them in a non-dependent context, so without this it
// compiles clean, warns only under -Wundefined-func-template (which -isystem hides from every
// find_package consumer), and emits an undefined reference. Free when core/patterns.h got
// there first -- QB_CORE_H makes the second inclusion a no-op.
#include <qb/core/VirtualCore.h>

namespace qb {

namespace detail {

/**
 * @brief Shared state for one in-flight discovery (ping = single reply, require = collect window).
 * @details Registers an `ask_slot` in the per-core continuation registry (the same one ask uses), so
 *          replies are delivered uniformly whether the actor is active OR still *Activating* — the
 *          activation gate routes correlated replies through that registry. Multi-shot: its deliver
 *          thunk never sets `slot.done`, so successive `RequireEvent` replies keep arriving until the
 *          discovery deregisters.
 */
struct discovery_state {
    std::vector<std::pair<std::uint32_t, qb::ActorId>> found;          ///< (type, responder) replies
    bool                                               single = false; ///< ping stops at the first reply
    bool                                               done   = false;
    qb::io::async::cancellation_token                  token; ///< actor scope (cancel-on-kill)
    std::coroutine_handle<>                            waiter{};
    std::exception_ptr                                 failure;
    qb::detail::ask_slot                               slot{}; ///< entry in the continuation registry

    void
    wake() noexcept {
        if (waiter)
            qb::io::async::schedule_via_current(std::exchange(waiter, std::coroutine_handle<>{}));
    }
    void
    deliver(std::uint32_t type, qb::ActorId src) {
        if (done)
            return;
        found.emplace_back(type, src);
        if (single) { // ping: first reply resolves it; require: collect until the window elapses
            done = true;
            wake();
        }
    }
    static void
    deliver_thunk(void *self, qb::Event &ev) noexcept {
        auto *st = static_cast<discovery_state *>(self);
        auto &re = static_cast<qb::RequireEvent &>(ev); // type registered ⇒ derives CorrelatedEvent
        // An answer there is no memory to keep ends the discovery with its exception: a part of the actors reads as all of them.
        try {
            st->deliver(re.type, re.getSource());
        } catch (...) {
            st->failure = std::current_exception();
            st->done    = true;
            st->wake();
        }
    }
};

/** @brief Parks the ping/require coroutine until a resolving reply, the time window, or a kill. */
struct discovery_awaiter {
    static constexpr char const *qb_suspension_kind = "require"; ///< suspension tracking (coroutine/tracking.h)

    std::shared_ptr<discovery_state>               st;
    qb::duration                                   timeout;
    std::uint64_t                                  id;
    qb::detail::request_deadline                   deadline{}; ///< the window, in the core's clock (no `ev_timer`)
    qb::io::async::cancellation_token::cancel_hook _hook{&on_timeout, this};

    discovery_awaiter(std::shared_ptr<discovery_state> s, qb::duration t, std::uint64_t i)
        : st(std::move(s))
        , timeout(t)
        , id(i) {}
    discovery_awaiter(const discovery_awaiter &)            = delete;
    discovery_awaiter &operator=(const discovery_awaiter &) = delete;
    ~discovery_awaiter() {
        stop_timer();
        _hook.unlink();                 // out of the token's hooks, O(1), whether or not cancel() fired it
        qb::detail::ask_unregister(id); // idempotent; covers a destroy-without-resume (matches ask_awaiter)
    }

    [[nodiscard]] bool
    await_ready() const noexcept {
        return st->token.is_cancelled() || st->done;
    }
    bool
    await_suspend(std::coroutine_handle<> h) {
        ::qb::io::async::detail::track_suspension(h.address(), qb_suspension_kind);
        st->waiter = h;
        if (timeout.count() > 0)
            qb::detail::deadline_arm(deadline, timeout, &discovery_awaiter::on_timeout, this);
        (void) st->token.link(_hook); // O(1), nothing built: cancel() wakes it as the window's end does
        return true;
    }
    void
    await_resume() {
        stop_timer();
        // Out of the token's hooks, O(1), whether or not cancel() fired it (it is linked again at the next wait).
        _hook.unlink();
        st->waiter = {};
        qb::detail::ask_unregister(id); // leave the continuation registry
        if (st->failure)
            std::rethrow_exception(st->failure);
        if (st->token.is_cancelled())
            throw qb::io::async::cancelled_error{}; // killed mid-discovery
        // else: st->found holds the responders (empty on timeout)
    }

private:
    void
    stop_timer() noexcept {
        qb::detail::deadline_disarm(deadline); // idempotent
    }
    static void
    on_timeout(void *self) noexcept {
        // `self` is never null: the deadline and the hook are both armed with `this`.
        auto *me = static_cast<discovery_awaiter *>(self);
        me->st->wake(); // window elapsed (require) / no reply (ping); a kill, through the token's hook
    }
};

/// Take the registry entry for a discovery owned by `owner`, bound to `st`; returns its id.
[[nodiscard]] inline std::uint64_t
take_discovery(discovery_state &st, qb::ActorId owner) {
    // Bound before the request is sent: refused here, nothing was asked.
    st.slot.owner   = owner;
    st.slot.done    = false;
    st.slot.self    = &st;
    st.slot.deliver = &discovery_state::deliver_thunk;
    // Make `RequireEvent` recognisable to the activation gate so replies reach an Activating asker.
    qb::detail::ask_register_type<qb::RequireEvent>();
    return qb::detail::ask_take(owner, &st.slot);
}

} // namespace detail

/**
 * @brief Targeted liveness probe: is `target` alive and responsive within `timeout`?
 * @ingroup Patterns
 * @param ctx The spawning coroutine's context (its scope cancels the wait on kill).
 * @param target The actor to probe.
 * @param timeout Max time to wait for the reply (defaults to 1 s).
 * @return `task<bool>` — `true` if `target` replied in time, `false` otherwise.
 * @throws qb::io::async::cancelled_error if the probing actor is killed while waiting.
 * @throws std::bad_alloc when there is no memory to wait for the reply, or to keep it.
 * @details Sends a wildcard `PingEvent` (any live actor replies regardless of type). Works inside
 *          `onInit()` too — the reply is delivered through the continuation registry even while the
 *          asker is Activating. No `on(RequireEvent&)` handler needed (Actor routes it by default).
 */
[[nodiscard]] inline qb::io::async::task<bool>
ping(qb::ScopedCoroContext ctx, qb::ActorId target, qb::duration timeout = std::chrono::seconds{1}) {
    auto st                      = std::make_shared<detail::discovery_state>();
    st->single                   = true;
    st->token                    = ctx.token();
    const auto                id = detail::take_discovery(*st, ctx.id()); // takes (and binds) the registry entry
    detail::discovery_awaiter aw{st, timeout, id};                     // built BEFORE the send: its dtor gives the entry back if push_to throws
    ctx.template push_to<qb::PingEvent>(target, std::uint32_t{0}, id); // type 0 = wildcard liveness
    co_await aw;
    co_return !st->found.empty();
}

/**
 * @brief Discover all live actors of type `_Actor` reachable within `timeout`.
 * @ingroup Patterns
 * @tparam _Actor The actor type to discover.
 * @param ctx The spawning coroutine's context.
 * @param timeout Collection window (defaults to 200 ms) — replies arriving within it are gathered.
 * @return `task<std::vector<qb::ActorId>>` — the responders' ids (empty if none).
 * @throws qb::io::async::cancelled_error if the requesting actor is killed while waiting.
 * @throws std::bad_alloc when there is no memory to wait for the replies, or to keep one: never a part of them.
 * @details Broadcasts a typed `PingEvent` to every core and collects the `RequireEvent` replies for
 *          the whole window. Awaitable replacement for the legacy `require<_Actor>()` + the
 *          `on(RequireEvent&)` / `is<_Actor>()` dance. Works inside `onInit()` (discover-before-
 *          activate) — replies reach the Activating asker through the continuation registry. No
 *          `on(RequireEvent&)` handler needed (Actor routes it by default).
 * @code
 * auto workers = co_await qb::require<Worker>(ctx, 200ms);
 * for (auto id : workers) ctx.push_to<Job>(id, ...);
 * @endcode
 */
template <typename _Actor>
[[nodiscard]] qb::io::async::task<std::vector<qb::ActorId>>
require(qb::ScopedCoroContext ctx, qb::duration timeout = std::chrono::milliseconds{200}) {
    auto st                      = std::make_shared<detail::discovery_state>();
    st->single                   = false;
    st->token                    = ctx.token();
    const auto                id = detail::take_discovery(*st, ctx.id()); // takes (and binds) the registry entry
    detail::discovery_awaiter aw{st, timeout, id}; // built BEFORE the send: its dtor gives the entry back if broadcast throws
    ctx.template broadcast<qb::PingEvent>(static_cast<std::uint32_t>(qb::type_id<_Actor>()), id);
    co_await aw;
    std::vector<qb::ActorId> out;
    out.reserve(st->found.size());
    for (auto const &[type, src] : st->found) {
        (void) type; // single type broadcast → every reply matches _Actor
        out.push_back(src);
    }
    co_return out;
}

} // namespace qb

#endif // QB_CORE_PATTERNS_DISCOVERY_H
