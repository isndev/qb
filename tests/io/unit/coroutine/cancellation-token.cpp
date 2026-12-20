/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/coroutine/cancellation-token.cpp
 * @brief `qb::io::async::cancellation_token` state mechanics — pure logic, no event loop.
 *
 * The cancellation_token (qb/io/async/coroutine/cancellation.h) is a single-thread, shared-state
 * signal: an intrusively refcounted `state` (a plain, NON-atomic count — every copy lives on the
 * owning thread) holding a `cancelled` bool, a keyed `(id, callback)` list and an intrusive list of
 * embedded `cancel_hook` nodes. None
 * of these mechanics need the scheduler or a timer — they are deterministic value/state operations —
 * so every test here is a true UNIT test (no `init()`, no `spawn()`, no `run_for()`). The loop-driven
 * cancellation-aware awaiters (`cancellable_sleep`, `check_cancelled`, `yield_or_cancel`,
 * `make_cancellable`) live in system/async/cancellation-awaiters.cpp; the `with_deadline` combinator
 * lives in system/async/deadline-combinator.cpp.
 *
 * Contracts proven here:
 *   - construct → not cancelled; `cancel()` → cancelled; `cancel()` is idempotent (fires once).
 *   - a copy shares the same state (cancel through one observes through the other).
 *   - `on_cancel` fires on `cancel()`, and fires *inline* (returning id 0) if already cancelled.
 *   - `throw_if_cancelled` is a no-op until cancelled, then throws `cancelled_error`.
 *   - `remove_on_cancel(id)` deregisters exactly one callback by id; it is a safe no-op after
 *     cancellation and for id 0 — this is the core of the unbounded-callback-growth fix, so a
 *     register/remove loop must keep the callback set bounded (size 1 then empty, 10000×).
 *   - an id is issued once: a removed id never removes a later registration that took its storage,
 *     and a seeded mix of registrations and removals (live, removed, 0, never issued) holds exactly
 *     the live set, each of which fires once (QB-1284: both steps O(1), no scan).
 *   - inside `cancel()`'s walk, a callback removing itself, one already fired or a later one, and a
 *     registration (run inline, id 0), each with the outcome it has always had; after a callback
 *     throws, the registrations left stay removable.
 *   - a callable's destructor may register, remove or drop the token's last copy -- in a removal, while the
 *     callbacks grow, inside `cancel()`'s walk -- with SMALL callables too (libc++ copies one when its
 *     std::function moves): every registration is kept under an id of its own, nothing `cancel()` ran is
 *     destroyed or read again, and the state goes only once the token is done with it.
 *   - the empty/null token (`null_token`) owns no state: never cancels, allocates nothing,
 *     `on_cancel` returns 0 and drops the callback.
 *   - the refcount: copy = +1, move = transfer, self-assignment is safe, the state lives exactly as
 *     long as its last handle, and `cancel()` survives a callback dropping the last other handle.
 *   - `cancel_hook`: `link` is O(1) and allocates nothing; a hook fires once, is detached BEFORE it
 *     fires (so `unlink()` from inside a firing hook — of itself or of a sibling — is legal and a
 *     sibling unlinked that way never fires); hooks fire before `on_cancel` callbacks; `link` on an
 *     already-cancelled token fires inline and returns false; on an empty token it returns false
 *     and never fires; `unlink` is idempotent; a link/unlink loop leaves the list empty.
 *
 * Split out of the former coroutine/test-coroutine-cancellation.cpp (unit half). The vacuous
 * `SUCCEED()` no-op-safety test is strengthened to assert observable callback-set state instead.
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <random>
#include <set>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <qb/io/async/coroutine.h>

using qb::io::async::cancellation_token;
using qb::io::async::cancelled_error;
using qb::io::async::null_token;

// ---------------------------------------------------------------------------
// Basic cancel / query
// ---------------------------------------------------------------------------

TEST(CancellationToken, StartsUncancelledThenCancels) {
    cancellation_token token;
    EXPECT_FALSE(token.is_cancelled());
    EXPECT_TRUE(static_cast<bool>(token)) << "a default token owns shared state";

    token.cancel();
    EXPECT_TRUE(token.is_cancelled());
}

TEST(CancellationToken, CopySharesState) {
    cancellation_token token1;
    cancellation_token token2 = token1;

    EXPECT_FALSE(token1.is_cancelled());
    EXPECT_FALSE(token2.is_cancelled());

    token1.cancel();

    // Both views observe the cancellation through the shared state.
    EXPECT_TRUE(token1.is_cancelled());
    EXPECT_TRUE(token2.is_cancelled());
}

TEST(CancellationToken, CancelIsIdempotentFiresCallbackOnce) {
    cancellation_token token;
    std::atomic<int>   callback_count{0};

    token.on_cancel([&callback_count]() { ++callback_count; });

    token.cancel();
    token.cancel();
    token.cancel();

    EXPECT_EQ(callback_count.load(), 1) << "repeated cancel() must fire the callback exactly once";
    EXPECT_TRUE(token.is_cancelled());
}

// ---------------------------------------------------------------------------
// on_cancel firing semantics
// ---------------------------------------------------------------------------

TEST(CancellationToken, OnCancelFiresWhenCancelled) {
    cancellation_token token;
    std::atomic<bool>  invoked{false};

    const auto id = token.on_cancel([&invoked]() { invoked = true; });
    EXPECT_NE(id, 0u) << "registering on a live token returns a real id";
    EXPECT_FALSE(invoked.load());

    token.cancel();
    EXPECT_TRUE(invoked.load());
}

TEST(CancellationToken, OnCancelFiresInlineWhenAlreadyCancelledAndReturnsZero) {
    cancellation_token token;
    token.cancel();

    std::atomic<bool> invoked{false};
    const auto        id = token.on_cancel([&invoked]() { invoked = true; });

    EXPECT_TRUE(invoked.load()) << "late subscriber on an already-cancelled token must run inline";
    EXPECT_EQ(id, 0u) << "an inline-fired callback leaves nothing to deregister → id 0";
    EXPECT_TRUE(token.get_state()->callbacks.empty());
}

// ---------------------------------------------------------------------------
// throw_if_cancelled
// ---------------------------------------------------------------------------

TEST(CancellationToken, ThrowIfCancelled) {
    cancellation_token token;
    EXPECT_NO_THROW(token.throw_if_cancelled());

    token.cancel();
    EXPECT_THROW(token.throw_if_cancelled(), cancelled_error);
}

// ---------------------------------------------------------------------------
// remove_on_cancel — the unbounded-growth fix
// ---------------------------------------------------------------------------

TEST(CancellationToken, RemoveOnCancelDeregistersExactlyOne) {
    cancellation_token token;
    std::atomic<int>   a{0}, b{0}, c{0};

    const auto id_a = token.on_cancel([&a]() { ++a; });
    const auto id_b = token.on_cancel([&b]() { ++b; });
    const auto id_c = token.on_cancel([&c]() { ++c; });
    EXPECT_NE(id_a, 0u);
    EXPECT_NE(id_b, 0u);
    EXPECT_NE(id_c, 0u);
    EXPECT_EQ(token.get_state()->live_callbacks(), 3u);

    token.remove_on_cancel(id_b); // drop the middle one
    EXPECT_EQ(token.get_state()->live_callbacks(), 2u);

    token.cancel();
    EXPECT_EQ(a.load(), 1);
    EXPECT_EQ(b.load(), 0) << "the deregistered callback must not fire";
    EXPECT_EQ(c.load(), 1);
}

TEST(CancellationToken, RemoveOnCancelIsSafeAfterCancelAndForZeroId) {
    cancellation_token token;
    std::atomic<bool>  fired{false};
    const auto         id = token.on_cancel([&fired]() { fired = true; });

    token.cancel();
    EXPECT_TRUE(fired.load());
    EXPECT_TRUE(token.get_state()->callbacks.empty()) << "cancel() consumes the callback list";

    // Both of these must be safe no-ops (the entry is already gone; id 0 is reserved).
    token.remove_on_cancel(id);
    token.remove_on_cancel(0);
    EXPECT_TRUE(token.get_state()->callbacks.empty());
}

TEST(CancellationToken, CallbacksDoNotAccumulateAcrossRegisterRemoveLoop) {
    cancellation_token token;
    // Before the fix, on_cancel had no removal path, so a long-lived (actor-scope) token grew one
    // std::function per iteration forever. The set must stay bounded under register/remove churn.
    for (int i = 0; i < 10000; ++i) {
        const auto id = token.on_cancel([]() {});
        EXPECT_EQ(token.get_state()->live_callbacks(), 1u);
        token.remove_on_cancel(id);
        EXPECT_EQ(token.get_state()->live_callbacks(), 0u);
        EXPECT_EQ(token.get_state()->callbacks.taken(), 1u) << "a registration reuses the slot a removal freed";
    }

    std::atomic<int> fired{0};
    (void) token.on_cancel([&fired]() { ++fired; });
    token.cancel();
    EXPECT_EQ(fired.load(), 1) << "only the single live callback survives to fire";
}

// ---------------------------------------------------------------------------
// remove_on_cancel — an id names one registration for the token's whole life
// ---------------------------------------------------------------------------

TEST(CancellationToken, ARemovedIdNeverRemovesALaterRegistration) {
    static_assert(std::is_same_v<cancellation_token::id_type, std::uint64_t>, "the id stays 64 bits wide");
    cancellation_token                       token;
    std::vector<cancellation_token::id_type> removed;
    // Register and remove, over and over: each later registration takes the storage the previous one left.
    for (int i = 0; i < 1000; ++i) {
        const auto id = token.on_cancel([]() {});
        ASSERT_NE(id, 0u);
        removed.push_back(id);
        token.remove_on_cancel(id);
    }
    int        fired = 0;
    const auto live  = token.on_cancel([&fired]() { ++fired; });
    ASSERT_NE(live, 0u);
    std::set<cancellation_token::id_type> distinct(removed.begin(), removed.end());
    distinct.insert(live);
    EXPECT_EQ(distinct.size(), removed.size() + 1) << "an id was issued twice";
    for (const auto id : removed)
        token.remove_on_cancel(id); // every earlier id, removed again: none of them is the live registration
    EXPECT_EQ(token.get_state()->live_callbacks(), 1u) << "a removed id removed a later registration";
    token.cancel();
    EXPECT_EQ(fired, 1);
}

namespace cancellation_token_test {
// A registration of the model below: its id, and whether it is still registered.
struct registration {
    cancellation_token::id_type id;
    bool                        live;
};
} // namespace cancellation_token_test

TEST(CancellationToken, RegistrationsAndRemovalsInAnyOrderMatchAModel) {
    // A seeded mix of registrations, removals of live ids in any order, removals of ids already removed, of 0 and of
    // ids never issued. After each step the token holds exactly the live registrations, in as many slots as were
    // ever live at once (a registration takes a freed slot first); at cancel() each fires once, and nothing else does.
    using cancellation_token_test::registration;
    std::mt19937_64           rng(20261215u);
    cancellation_token        token;
    std::vector<registration> all;
    std::vector<std::size_t>  live; // indices into `all`
    std::vector<int>          fired;
    std::size_t               most = 0; // the most registrations live at once
    all.reserve(20000);
    fired.reserve(20000);
    std::set<cancellation_token::id_type> issued;
    for (int step = 0; step < 20000; ++step) {
        const auto pick = rng() % 10;
        if (pick < 5 || live.empty()) {
            const std::size_t at = all.size();
            fired.push_back(0);
            const auto id = token.on_cancel([&fired, at]() { ++fired[at]; });
            ASSERT_NE(id, 0u);
            ASSERT_TRUE(issued.insert(id).second) << "an id was issued twice, at step " << step;
            all.push_back({id, true});
            live.push_back(at);
        } else if (pick < 8) {
            const std::size_t k = static_cast<std::size_t>(rng() % live.size());
            token.remove_on_cancel(all[live[k]].id);
            all[live[k]].live = false;
            live[k]           = live.back();
            live.pop_back();
        } else if (pick < 9) {
            const auto &any = all[static_cast<std::size_t>(rng() % all.size())];
            if (!any.live)
                token.remove_on_cancel(any.id); // removed already: nothing happens
        } else {
            auto never = rng();
            while (issued.count(never) != 0)
                never = rng();
            token.remove_on_cancel(rng() % 2 ? never : cancellation_token::id_type{0}); // never issued, or 0: nothing
        }
        ASSERT_EQ(token.get_state()->live_callbacks(), live.size()) << "at step " << step;
        most = std::max(most, live.size());
        ASSERT_EQ(token.get_state()->callbacks.taken(), most) << "at step " << step << ": a slot taken, one free";
    }
    token.cancel();
    for (std::size_t i = 0; i < all.size(); ++i)
        ASSERT_EQ(fired[i], all[i].live ? 1 : 0) << "registration " << i << (all[i].live ? " (live)" : " (removed)");
}

// A slot's last generation retires it: removed under generation 2^32 - 1, it never goes back to the free list, so
// none of its ids comes back. The case writes the slot's word (documented on `callback_slots::slot`) to reach that
// generation without 2^32 registrations.
TEST(CancellationToken, ASlotsLastGenerationRetiresIt) {
    cancellation_token token;
    auto *const        state = token.get_state();
    token.remove_on_cancel(token.on_cancel([] {})); // slot 0, free under generation 2
    ASSERT_EQ(state->callbacks.taken(), 1u);
    auto &word      = state->callbacks.at(0).word;
    word            = (std::uint64_t{0xffffffffu} << 32) | (word & 0xffffffffu); // free under the last generation
    const auto last = token.on_cancel([] {});
    ASSERT_EQ(last, std::uint64_t{0xffffffffu} << 32) << "slot 0 under its last generation";
    token.remove_on_cancel(last);
    EXPECT_EQ(state->live_callbacks(), 0u);
    int        fired = 0;
    const auto next  = token.on_cancel([&fired] { ++fired; });
    EXPECT_EQ(next, (std::uint64_t{1} << 32) | 1u) << "the retired slot was taken again";
    EXPECT_EQ(state->callbacks.taken(), 2u);
    token.remove_on_cancel(last); // retired: nothing
    EXPECT_EQ(state->live_callbacks(), 1u);
    token.cancel();
    EXPECT_EQ(fired, 1);
}

namespace cancellation_token_test {
// What a callable holding it does when it dies: registers 64 callbacks on `token`, each counting into `fired`.
struct registers_when_destroyed {
    cancellation_token *token;
    int                *fired;
    registers_when_destroyed(cancellation_token *t, int *f)
        : token(t)
        , fired(f) {}
    registers_when_destroyed(const registers_when_destroyed &)            = delete;
    registers_when_destroyed &operator=(const registers_when_destroyed &) = delete;
    ~registers_when_destroyed() {
        for (int i = 0; i < 64; ++i)
            (void) token->on_cancel([f = fired] { ++*f; });
    }
};
} // namespace cancellation_token_test

// The callable a removal destroys dies where it is, its slot out of the token's books: a destructor that registers on
// the same token (same thread, legal) takes other slots and grows `callbacks`, which moves no slot, and every one of
// its registrations stays. The token's only callback, then the first of two.
TEST(CancellationToken, ACallableThatRegistersWhenItsRemovalDestroysItLosesNothing) {
    for (int others = 0; others < 2; ++others) {
        cancellation_token token;
        int                fired = 0, other = 0, removed = 0;
        auto               guard = std::make_shared<cancellation_token_test::registers_when_destroyed>(&token, &fired);
        const auto         id    = token.on_cancel([guard, &removed] { ++removed; });
        if (others != 0)
            (void) token.on_cancel([&other] { ++other; });
        guard.reset(); // the callable holds the last reference
        token.remove_on_cancel(id);
        EXPECT_EQ(token.get_state()->live_callbacks(), 64u + static_cast<unsigned>(others)) << others << " other callback(s)";
        token.remove_on_cancel(id); // removed already
        token.cancel();
        EXPECT_EQ(fired, 64) << others << " other callback(s): a registration made by the destructor was lost";
        EXPECT_EQ(other, others);
        EXPECT_EQ(removed, 0);
    }
}

namespace cancellation_token_test {
// What a SMALL callable holds -- two pointers: alone in a closure, 16 bytes, nothrow copyable, so libc++ keeps it in the
// std::function's own buffer and copies it when that std::function moves. Every copy that dies while `armed` registers
// `per_death` callbacks on `token`, each counting into `fired`, and records their ids. Its copy constructor uses no
// token (on_cancel's precondition); its destructor may.
struct registers_on_every_death {
    cancellation_token                                     *token;
    int                                                    *fired;
    static inline bool                                      armed     = false;
    static inline int                                       per_death = 0;
    static inline int                                       deaths    = 0;
    static inline int                                       calls     = 0; // calls of a callable holding one
    static inline std::vector<cancellation_token::id_type> *ids       = nullptr;

    registers_on_every_death(cancellation_token *t, int *f) noexcept
        : token(t)
        , fired(f) {}
    registers_on_every_death(const registers_on_every_death &) noexcept            = default;
    registers_on_every_death &operator=(const registers_on_every_death &) noexcept = default;
    ~registers_on_every_death() {
        if (!armed)
            return;
        ++deaths;
        for (int i = 0; i < per_death; ++i) {
            const auto id = token->on_cancel([f = fired] { ++*f; });
            if (ids)
                ids->push_back(id);
        }
    }
    static void
    arm(int registrations, std::vector<cancellation_token::id_type> *into) {
        armed     = true;
        per_death = registrations;
        deaths    = 0;
        calls     = 0;
        ids       = into;
    }
    static void
    disarm() {
        armed = false;
        ids   = nullptr;
    }
};
} // namespace cancellation_token_test

// A small callable whose every copy registers 8 callbacks when it dies, removed: whatever dies -- the callable, and
// any copy a std::function move left behind -- dies where nothing of the token is half written, and every
// registration its death makes is kept under an id of its own. At e17431a3, libc++ left a copy in the entry the
// removal had already freed; its death's first registration rebuilt that very entry under it, and the next ones
// reallocated the storage it ran in.
TEST(CancellationToken, ASmallCallableWhoseEveryCopyRegistersWhenItDiesKeepsThemAllWhenRemoved) {
    using cancellation_token_test::registers_on_every_death;
    cancellation_token                       token;
    int                                      fired = 0;
    std::vector<cancellation_token::id_type> made;
    auto                                     callable = [r = registers_on_every_death{&token, &fired}] {
        ++registers_on_every_death::calls;
    };
    static_assert(sizeof(callable) == 16 && std::is_nothrow_copy_constructible_v<decltype(callable)>);
    const auto id = token.on_cancel(callable);
    registers_on_every_death::arm(8, &made);
    token.remove_on_cancel(id);
    registers_on_every_death::disarm();
    ASSERT_GE(registers_on_every_death::deaths, 1) << "the removal destroyed the callable";
    ASSERT_EQ(made.size(), 8u * static_cast<std::size_t>(registers_on_every_death::deaths));
    std::set<cancellation_token::id_type> distinct(made.begin(), made.end());
    EXPECT_EQ(distinct.size(), made.size()) << "an id was issued twice";
    EXPECT_EQ(distinct.count(0), 0u) << "a registration on a live token was not made";
    EXPECT_EQ(token.get_state()->live_callbacks(), made.size()) << "a registration made by a death was lost";
    token.remove_on_cancel(id); // removed already
    token.cancel();
    EXPECT_EQ(fired, static_cast<int>(made.size()));
    EXPECT_EQ(registers_on_every_death::calls, 0) << "the removed callable ran";
}

// The same small callable, then 40 more registrations: the callbacks grow through several segments, and every id the
// token returned -- the 40 and the ones a death of a copy got -- names one registration; removing each of the latter
// removes that one alone, and cancel() runs every other once. At e17431a3, libc++'s vector moved the small callable by
// copying it at each growth: the death of the old copy registered in the middle of the growth, that registration was
// lost, and its id was the id of the next registration.
TEST(CancellationToken, RegistrationsMadeByADeathWhileTheCallbacksGrowKeepIdsOfTheirOwn) {
    using cancellation_token_test::registers_on_every_death;
    cancellation_token                       token;
    int                                      fired = 0, plain = 0;
    std::vector<cancellation_token::id_type> nested, outer;
    (void) token.on_cancel([r = registers_on_every_death{&token, &fired}] { ++registers_on_every_death::calls; });
    registers_on_every_death::arm(1, &nested);
    for (int i = 0; i < 40; ++i)
        outer.push_back(token.on_cancel([&plain] { ++plain; }));
    registers_on_every_death::disarm();
    std::set<cancellation_token::id_type> distinct(outer.begin(), outer.end());
    distinct.insert(nested.begin(), nested.end());
    EXPECT_EQ(distinct.size(), outer.size() + nested.size()) << "an id was issued twice";
    EXPECT_EQ(distinct.count(0), 0u) << "a registration on a live token was not made";
    ASSERT_EQ(token.get_state()->live_callbacks(), 1 + outer.size() + nested.size()) << "a registration made during a growth was lost";
    for (const auto id : nested) {
        const auto before = token.get_state()->live_callbacks();
        token.remove_on_cancel(id);
        EXPECT_EQ(token.get_state()->live_callbacks(), before - 1) << "removing one id removed another registration";
    }
    token.cancel();
    EXPECT_EQ(plain, 40) << "a removal of a nested id removed one of the 40";
    EXPECT_EQ(fired, 0);
    EXPECT_EQ(registers_on_every_death::calls, 1);
}

namespace cancellation_token_test {
// A small callable's state whose death, while `armed`, removes the registration `*target` names.
struct removes_on_death {
    cancellation_token                *token;
    const cancellation_token::id_type *target;
    static inline bool                 armed = false;
    ~removes_on_death() {
        if (armed)
            token->remove_on_cancel(*target); // same thread, the token alive: legal
    }
};
} // namespace cancellation_token_test

// Two small callables: the first's death removes the second, the second arms that death and holds a shared_ptr. No
// callable cancel() has run is destroyed or read again after its run: the shared_ptr is released once. At e17431a3,
// libc++ left a copy of each in its entry, cancel()'s final clear() destroyed them from the last, and the first's death
// found the second's destroyed entry still under its id: it copied it and destroyed it again (a heap-use-after-free).
TEST(CancellationToken, ADeathRemovingALaterCallbackAfterCancelRanItTouchesNothing) {
    using cancellation_token_test::removes_on_death;
    cancellation_token          token;
    cancellation_token::id_type second  = 0;
    auto                        payload = std::make_shared<int>(42);
    (void) token.on_cancel([r = removes_on_death{&token, &second}] {});
    second = token.on_cancel([p = payload] { removes_on_death::armed = true; });
    ASSERT_EQ(payload.use_count(), 2);
    token.cancel();
    removes_on_death::armed = false;
    EXPECT_EQ(payload.use_count(), 1) << "a callable cancel() ran was destroyed twice";
    EXPECT_EQ(*payload, 42);
}

namespace cancellation_token_test {
// An object that owns a token, held only by a callback registered on that token: the callback's death destroys the
// owner, so the token's last copy goes while the token is in the middle of something.
struct token_owner {
    cancellation_token          token;
    cancellation_token::id_type id        = 0;
    int                        *destroyed = nullptr;
    int                        *ran       = nullptr;
    ~token_owner() {
        ++*destroyed;
    }
};
} // namespace cancellation_token_test

// remove_on_cancel() on a callback that holds the last owner of the token: its destructor drops the token's last copy
// from inside the removal; the state goes once the removal is done with it, with the other callback still registered.
TEST(CancellationToken, ADeathThatDropsTheTokensLastCopyDuringItsRemovalIsDefined) {
    using cancellation_token_test::token_owner;
    int         destroyed = 0, other = 0, ran = 0;
    auto        owner = std::make_shared<token_owner>();
    auto *const raw   = owner.get();
    raw->destroyed    = &destroyed;
    raw->ran          = &ran;
    raw->id           = raw->token.on_cancel([owner] { ++*owner->ran; }); // 16 bytes: small, as in libc++'s buffer
    (void) raw->token.on_cancel([&other] { ++other; });
    owner.reset(); // the first callback holds the owner: a cycle
    raw->token.remove_on_cancel(raw->id);
    EXPECT_EQ(destroyed, 1) << "the removal destroyed the callable, the owner, the token and its state";
    EXPECT_EQ(other, 0);
    EXPECT_EQ(ran, 0);
}

// cancel() through the token a callback's owner holds: that callback's death, after its run, drops the token's last
// copy from inside the walk; the walk goes on to the next callback, and the state goes once cancel() is done.
TEST(CancellationToken, ADeathThatDropsTheTokensLastCopyWhileCancelRunsLeavesTheRestToRun) {
    using cancellation_token_test::token_owner;
    int         destroyed = 0, other = 0, ran = 0;
    auto        owner = std::make_shared<token_owner>();
    auto *const raw   = owner.get();
    raw->destroyed    = &destroyed;
    raw->ran          = &ran;
    raw->id           = raw->token.on_cancel([owner] { ++*owner->ran; });
    (void) raw->token.on_cancel([&other] { ++other; });
    owner.reset();
    raw->token.cancel();
    EXPECT_EQ(ran, 1);
    EXPECT_EQ(other, 1) << "the walk stopped where the token's last copy went";
    EXPECT_EQ(destroyed, 1);
}

namespace cancellation_token_test {
// What a callable holds whose destruction, by its state's own destruction, reaches the token: `action` runs when it dies.
struct on_death {
    std::function<void()> action;
    ~on_death() {
        if (action)
            action();
    }
};

// What the state's destruction let a dying callable do through a live token being reassigned.
enum class through_reassigned { copy, remove, reg, cancel, grow };

// A live token, a sibling callback and a callback holding the only owner of an `on_death` whose action reaches the token;
// the token is reassigned (`token = cancellation_token{}`): its old state goes, and with it the callable. Returns the
// reassigned token.
inline cancellation_token
reassign_under_a_dying_callable(through_reassigned what, cancellation_token &token, cancellation_token &seen) {
    const auto sibling = token.on_cancel([] {});
    auto       death   = std::make_shared<on_death>();
    switch (what) {
        case through_reassigned::copy:
            death->action = [&token, &seen] {
                seen = token;
            };
            break;
        case through_reassigned::remove:
            death->action = [&token, sibling] {
                token.remove_on_cancel(sibling);
            };
            break;
        case through_reassigned::reg:
            death->action = [&token] {
                (void) token.on_cancel([] {});
            };
            break;
        case through_reassigned::cancel:
            death->action = [&token] {
                token.cancel();
            };
            break;
        case through_reassigned::grow:
            for (int i = 0; i < 14; ++i)
                (void) token.on_cancel([] {});
            death->action = [&token] { // 3 more, past slot 15, where the slots' table changes
                for (int i = 0; i < 3; ++i)
                    (void) token.on_cancel([] {});
            };
            break;
    }
    (void) token.on_cancel([death] {}); // 16 bytes: small, as in libc++'s buffer; the only owner
    death.reset();
    token = cancellation_token{}; // the old state goes, and the dying callable reaches `token`
    return token;
}
} // namespace cancellation_token_test

// A live token reassigned: the old state's destruction destroys the callables still registered, and one that reaches the
// token through the object being reassigned finds it naming its new state, never the dying one. At 3549be2f the token
// still named the old state while it died: a copy, a removal, a registration or a cancel() through it raised its count
// from 0 and dropped it again, deleting the state a second time inside its own destructor; registrations past slot 15
// swapped the table the destructor was walking. One case per shape.
TEST(CancellationToken, AReassignedTokenCopiedByADyingCallableIsTheNewOne) {
    cancellation_token token, seen{qb::io::async::null_token};
    (void) cancellation_token_test::reassign_under_a_dying_callable(cancellation_token_test::through_reassigned::copy, token, seen);
    EXPECT_EQ(seen.get_state(), token.get_state()) << "the dying callable copied the new token";
}

TEST(CancellationToken, AReassignedTokenADyingCallableRemovesFromIsTheNewOne) {
    cancellation_token token, seen{qb::io::async::null_token};
    (void) cancellation_token_test::reassign_under_a_dying_callable(cancellation_token_test::through_reassigned::remove, token, seen);
    EXPECT_EQ(token.get_state()->live_callbacks(), 0u);
}

TEST(CancellationToken, AReassignedTokenADyingCallableRegistersOnIsTheNewOne) {
    cancellation_token token, seen{qb::io::async::null_token};
    (void) cancellation_token_test::reassign_under_a_dying_callable(cancellation_token_test::through_reassigned::reg, token, seen);
    EXPECT_EQ(token.get_state()->live_callbacks(), 1u) << "the registration went to the new token";
}

TEST(CancellationToken, AReassignedTokenADyingCallableCancelsIsTheNewOne) {
    cancellation_token token, seen{qb::io::async::null_token};
    (void) cancellation_token_test::reassign_under_a_dying_callable(cancellation_token_test::through_reassigned::cancel, token, seen);
    EXPECT_TRUE(token.is_cancelled()) << "the dying callable cancelled the new token";
}

TEST(CancellationToken, AReassignedTokenADyingCallableGrowsPastSlot15IsTheNewOne) {
    cancellation_token token, seen{qb::io::async::null_token};
    (void) cancellation_token_test::reassign_under_a_dying_callable(cancellation_token_test::through_reassigned::grow, token, seen);
    EXPECT_EQ(token.get_state()->live_callbacks(), 3u) << "the registrations went to the new token";
}

// The same by a copy assignment (`token = other`): the token names the other's state before its old one goes.
TEST(CancellationToken, ATokenCopyAssignedNamesItsNewStateWhenTheOldOnesCallablesDie) {
    using cancellation_token_test::on_death;
    cancellation_token token, other, seen{qb::io::async::null_token};
    auto               death = std::make_shared<on_death>();
    death->action            = [&token, &seen] {
        seen = token;
    };
    (void) token.on_cancel([death] {});
    death.reset();
    token = other; // the old state goes, and the dying callable copies `token`
    EXPECT_EQ(token.get_state(), other.get_state());
    EXPECT_EQ(seen.get_state(), other.get_state()) << "the dying callable copied a token naming the dying state";
}

namespace cancellation_token_test {
// The last copy of a token, a sibling callback and a callback holding the only owner of an `on_death` whose action
// reaches the token being destroyed: copies it into `seen` (`copy`) or removes the sibling through it.
inline bool
drop_under_a_dying_callable(bool copy, cancellation_token &seen) {
    auto *const token   = new cancellation_token;
    const auto  sibling = token->on_cancel([] {});
    bool        ran     = false;
    auto        death   = std::make_shared<on_death>();
    if (copy)
        death->action = [token, &seen, &ran] {
            seen = *token;
            ran  = true;
        };
    else
        death->action = [token, sibling, &ran] {
            token->remove_on_cancel(sibling);
            ran = true;
        };
    (void) token->on_cancel([death] {});
    death.reset();
    delete token; // the last copy: its state goes, and the dying callable reaches the token being destroyed
    return ran;
}
} // namespace cancellation_token_test

// The last copy dropped: the state's destruction destroys the callables still registered, and one that reaches the token
// through the object being destroyed finds it empty -- its copy is empty, its removal does nothing. At 3549be2f the
// dying object still named the dying state, which was deleted a second time.
TEST(CancellationToken, ADroppedTokenCopiedByADyingCallableIsEmpty) {
    cancellation_token seen{qb::io::async::null_token};
    EXPECT_TRUE(cancellation_token_test::drop_under_a_dying_callable(true, seen));
    EXPECT_FALSE(static_cast<bool>(seen)) << "the dying callable copied a token naming the dying state";
}

TEST(CancellationToken, ADroppedTokenADyingCallableRemovesFromIsEmpty) {
    cancellation_token seen{qb::io::async::null_token};
    EXPECT_TRUE(cancellation_token_test::drop_under_a_dying_callable(false, seen));
}

// ---------------------------------------------------------------------------
// remove_on_cancel / on_cancel from inside cancel()'s walk
// ---------------------------------------------------------------------------

namespace cancellation_token_test {
// Four callbacks on `token`; the one at `remover` removes the registration at `removed` while cancel() walks them.
std::array<int, 4>
fire_with_a_removal(std::size_t remover, std::size_t removed) {
    cancellation_token                         token;
    std::array<int, 4>                         fired{};
    std::array<cancellation_token::id_type, 4> ids{};
    for (std::size_t i = 0; i < ids.size(); ++i)
        ids[i] = token.on_cancel([&token, &fired, &ids, i, remover, removed]() {
            ++fired[i];
            if (i == remover)
                token.remove_on_cancel(ids[removed]);
        });
    token.cancel();
    EXPECT_TRUE(token.get_state()->callbacks.empty());
    return fired;
}
} // namespace cancellation_token_test

TEST(CancellationToken, ACallbackRemovingItselfWhileCancelWalksLeavesEveryOtherToFire) {
    EXPECT_EQ(cancellation_token_test::fire_with_a_removal(1, 1), (std::array<int, 4>{1, 1, 1, 1}));
}

TEST(CancellationToken, ACallbackRemovingOneThatAlreadyFiredLeavesEveryOtherToFire) {
    EXPECT_EQ(cancellation_token_test::fire_with_a_removal(2, 0), (std::array<int, 4>{1, 1, 1, 1}));
}

TEST(CancellationToken, ACallbackRemovingALaterOneWhileCancelWalksKeepsItFromFiring) {
    EXPECT_EQ(cancellation_token_test::fire_with_a_removal(0, 2), (std::array<int, 4>{1, 1, 0, 1}));
}

TEST(CancellationToken, ACallbackRegisteringWhileCancelWalksRunsItInlineWithIdZero) {
    cancellation_token          token;
    int                         inline_fired = 0, other = 0;
    cancellation_token::id_type late = 1;
    (void) token.on_cancel([&]() {
        late = token.on_cancel([&inline_fired]() { ++inline_fired; });
        EXPECT_EQ(inline_fired, 1) << "a registration on a cancelled token runs at once";
    });
    (void) token.on_cancel([&other]() { ++other; });
    token.cancel();
    EXPECT_EQ(late, 0u);
    EXPECT_EQ(inline_fired, 1);
    EXPECT_EQ(other, 1);
    EXPECT_TRUE(token.get_state()->callbacks.empty());
}

// cancel() runs every callback: once its walk is done no slot is taken, so the state's destruction visits none.
TEST(CancellationToken, ACancelledTokenKeepsNoSlotTaken) {
    cancellation_token token;
    int                fired = 0;
    for (int i = 0; i < 20; ++i)
        (void) token.on_cancel([&fired] { ++fired; });
    token.cancel();
    EXPECT_EQ(fired, 20);
    EXPECT_EQ(token.get_state()->callbacks.taken(), 0u);
    EXPECT_EQ(token.get_state()->live_callbacks(), 0u);
}

TEST(CancellationToken, AfterACallbackThrowsTheRegistrationsLeftStayRemovable) {
    cancellation_token token;
    int                fired  = 0;
    const auto         first  = token.on_cancel([]() { throw std::runtime_error("callback failure"); });
    const auto         second = token.on_cancel([&fired]() { ++fired; });
    EXPECT_THROW(token.cancel(), std::runtime_error);
    EXPECT_TRUE(token.is_cancelled());
    EXPECT_EQ(fired, 0) << "the walk ends where the callback threw";
    EXPECT_EQ(token.get_state()->live_callbacks(), 1u) << "the one that threw ran: it is out, the second is left";
    token.remove_on_cancel(second);
    EXPECT_EQ(token.get_state()->live_callbacks(), 0u);
    token.remove_on_cancel(first);  // ran already
    token.remove_on_cancel(second); // removed already
    EXPECT_EQ(token.get_state()->live_callbacks(), 0u);
    token.cancel(); // cancelled already: nothing runs
    EXPECT_EQ(fired, 0);
}

// A registration takes the slot the last removal freed: registering one callback at a time -- a wait that registers
// and removes -- keeps one slot, however often it repeats, and the callbacks run in the order of their slots.
TEST(CancellationToken, OneCallbackAtATimeKeepsOneSlotAndAReusedSlotRunsInItsPlace) {
    cancellation_token token;
    for (int round = 0; round < 3; ++round) {
        auto const id = token.on_cancel([] {});
        EXPECT_NE(id, 0u);
        EXPECT_EQ(token.get_state()->callbacks.taken(), 1u) << "round " << round << ": a registration took a new slot";
        token.remove_on_cancel(id);
    }
    std::vector<int> order;
    auto const       first  = token.on_cancel([&order] { order.push_back(1); });
    auto const       second = token.on_cancel([&order] { order.push_back(2); });
    EXPECT_EQ(token.get_state()->callbacks.taken(), 2u) << "a second live callback takes the second slot";
    EXPECT_NE(first, second);
    token.remove_on_cancel(first);
    token.on_cancel([&order] { order.push_back(3); }); // the first slot, freed: it runs before the second
    EXPECT_EQ(token.get_state()->callbacks.taken(), 2u);
    token.cancel();
    EXPECT_EQ(order, (std::vector<int>{3, 2}));
}

// ---------------------------------------------------------------------------
// Empty / null token — owns no state, never cancels, allocates nothing
// ---------------------------------------------------------------------------

TEST(CancellationToken, NullTokenOwnsNoStateAndNeverCancels) {
    cancellation_token token{null_token};
    EXPECT_FALSE(static_cast<bool>(token)) << "an empty token owns no shared state";
    EXPECT_FALSE(token.is_cancelled());

    std::atomic<bool> fired{false};
    const auto        id = token.on_cancel([&fired]() { fired = true; });
    EXPECT_EQ(id, 0u) << "an empty token drops the callback and returns id 0";

    token.cancel(); // no-op on an empty token
    EXPECT_FALSE(token.is_cancelled());
    EXPECT_FALSE(fired.load()) << "an empty token never fires its dropped callback";
    EXPECT_NO_THROW(token.throw_if_cancelled());
    EXPECT_EQ(token.get_state(), nullptr);
}

// ---------------------------------------------------------------------------
// Intrusive refcount — same-thread, non-atomic, exact lifetime
// ---------------------------------------------------------------------------

TEST(CancellationToken, RefcountFollowsCopiesAndMoves) {
    cancellation_token a;
    auto *const        st = a.get_state();
    ASSERT_NE(st, nullptr);
    EXPECT_EQ(st->refs, 1u);

    cancellation_token b = a; // copy: +1
    EXPECT_EQ(st->refs, 2u);
    EXPECT_EQ(b.get_state(), st);

    cancellation_token c = std::move(b); // move: transfer, no change
    EXPECT_EQ(st->refs, 2u);
    EXPECT_EQ(c.get_state(), st);
    EXPECT_EQ(b.get_state(), nullptr) << "a moved-from token is empty";
    EXPECT_FALSE(static_cast<bool>(b));

    {
        cancellation_token d;
        d = a; // copy-assign over an owned state: releases d's own, acquires a's
        EXPECT_EQ(st->refs, 3u);
        cancellation_token &alias = d;
        d                         = alias; // self-assignment must neither free nor leak
        EXPECT_EQ(st->refs, 3u);
        EXPECT_EQ(d.get_state(), st);
        d = std::move(c); // move-assign: c's reference transfers, d's own is released
        EXPECT_EQ(st->refs, 2u);
        EXPECT_EQ(c.get_state(), nullptr);
    } // d dies: 2 -> 1
    EXPECT_EQ(st->refs, 1u) << "the state outlives exactly its handles";
}

TEST(CancellationToken, CancelSurvivesCallbackDroppingLastOtherHandle) {
    // A callback may release the last reference to the very token object `cancel()` runs on.
    // The state must outlive the walk regardless: cancel() holds a reference of its own.
    auto              *heap = new cancellation_token;
    cancellation_token keep = *heap; // second handle, so `delete heap` is not the last release
    auto *const        st   = keep.get_state();
    EXPECT_EQ(st->refs, 2u);

    int  fired           = 0;
    bool released_inside = false;
    (void) heap->on_cancel([&]() {
        ++fired;
        delete heap; // the token object being cancelled goes away mid-walk
        released_inside = true;
    });
    (void) keep.on_cancel([&]() { ++fired; }); // a second callback, after the deletion
    heap->cancel();
    EXPECT_TRUE(released_inside);
    EXPECT_EQ(fired, 2) << "the walk completes after its own token object was destroyed";
    EXPECT_TRUE(keep.is_cancelled());
    EXPECT_EQ(st->refs, 1u) << "only `keep` remains";
}

// ---------------------------------------------------------------------------
// cancel_hook — embedded, zero-allocation registration
// ---------------------------------------------------------------------------

namespace {

struct HookProbe {
    cancellation_token::cancel_hook hook{};
    int                             fired{0};
    HookProbe                      *sibling_to_unlink{nullptr}; // when set, the hook unlinks this sibling as it fires
    HookProbe() {
        hook.fire = &HookProbe::on_fire;
        hook.ctx  = this;
    }
    static void
    on_fire(void *ctx) noexcept {
        auto *self = static_cast<HookProbe *>(ctx);
        ++self->fired;
        self->hook.unlink(); // legal from inside: already detached, so a no-op
        if (self->sibling_to_unlink)
            self->sibling_to_unlink->hook.unlink();
    }
};

bool
hooks_empty(const cancellation_token &t) {
    const auto &head = t.get_state()->hooks;
    return head.next == &head && head.prev == &head;
}

} // namespace

TEST(CancellationToken, HookLinksFiresOnceAndIsDetachedBeforeFiring) {
    cancellation_token token;
    HookProbe          probe;
    EXPECT_FALSE(probe.hook.linked());
    EXPECT_TRUE(token.link(probe.hook));
    EXPECT_TRUE(probe.hook.linked());
    EXPECT_FALSE(hooks_empty(token));

    token.cancel();
    EXPECT_EQ(probe.fired, 1);
    EXPECT_FALSE(probe.hook.linked()) << "cancel() detaches a hook before invoking it";
    EXPECT_TRUE(hooks_empty(token));

    token.cancel(); // idempotent: the hook is gone, nothing fires twice
    EXPECT_EQ(probe.fired, 1);
}

TEST(CancellationToken, HookUnlinkedBeforeCancelNeverFires) {
    cancellation_token token;
    HookProbe          probe;
    ASSERT_TRUE(token.link(probe.hook));
    probe.hook.unlink();
    EXPECT_FALSE(probe.hook.linked());
    EXPECT_TRUE(hooks_empty(token));
    probe.hook.unlink(); // idempotent
    token.cancel();
    EXPECT_EQ(probe.fired, 0) << "an unlinked hook is not the token's to fire";
}

TEST(CancellationToken, HookFiringMayUnlinkASiblingWhichThenNeverFires) {
    // The ask_awaiter contract: a hook torn down by an earlier hook (an awaiter whose frame the
    // first one destroyed) must not fire. Link order is a stack, so `second` fires first.
    cancellation_token token;
    HookProbe          first, second;
    ASSERT_TRUE(token.link(first.hook));
    ASSERT_TRUE(token.link(second.hook));
    second.sibling_to_unlink = &first;

    token.cancel();
    EXPECT_EQ(second.fired, 1);
    EXPECT_EQ(first.fired, 0) << "unlinked from inside a firing sibling: never invoked";
    EXPECT_FALSE(first.hook.linked());
    EXPECT_TRUE(hooks_empty(token));
}

TEST(CancellationToken, HooksFireBeforeOnCancelCallbacks) {
    cancellation_token token;
    int                order = 0, hook_at = 0, callback_at = 0;
    (void) token.on_cancel([&]() { callback_at = ++order; });
    HookProbe probe;
    ASSERT_TRUE(token.link(probe.hook));
    // Rebind the hook to record its position (the probe's own fire is not needed here).
    struct Rec {
        int *order, *at;
    } rec{&order, &hook_at};
    probe.hook.fire = [](void *ctx) noexcept {
        auto *r = static_cast<Rec *>(ctx);
        *r->at  = ++*r->order;
    };
    probe.hook.ctx = &rec;

    token.cancel();
    EXPECT_EQ(hook_at, 1);
    EXPECT_EQ(callback_at, 2) << "embedded hooks run before the std::function callbacks";
}

TEST(CancellationToken, LinkOnCancelledTokenFiresInlineAndReturnsFalse) {
    cancellation_token token;
    token.cancel();
    HookProbe probe;
    EXPECT_FALSE(token.link(probe.hook));
    EXPECT_EQ(probe.fired, 1) << "same contract as on_cancel on a cancelled token: inline";
    EXPECT_FALSE(probe.hook.linked());
}

TEST(CancellationToken, LinkOnEmptyTokenReturnsFalseAndNeverFires) {
    cancellation_token token{null_token};
    HookProbe          probe;
    EXPECT_FALSE(token.link(probe.hook));
    EXPECT_FALSE(probe.hook.linked());
    token.cancel();
    EXPECT_EQ(probe.fired, 0);
}

TEST(CancellationToken, HooksDoNotAccumulateAcrossLinkUnlinkLoop) {
    // The `qb::ask` shape: link on every suspension, unlink on every completion, on one long-lived
    // actor-scope token. The list must be empty after each round trip and nothing else may fire.
    cancellation_token token;
    for (int i = 0; i < 10000; ++i) {
        HookProbe probe;
        ASSERT_TRUE(token.link(probe.hook));
        EXPECT_FALSE(hooks_empty(token));
        probe.hook.unlink();
        EXPECT_TRUE(hooks_empty(token));
    }
    HookProbe last;
    ASSERT_TRUE(token.link(last.hook));
    token.cancel();
    EXPECT_EQ(last.fired, 1) << "only the single live hook survives to fire";
    EXPECT_TRUE(token.get_state()->callbacks.empty());
}

// The cancellation awaiters are neither copyable nor movable (Huly QB-1000): each registers an on_cancel callback (or
// arms a timer) for its own coroutine and its destructor deregisters it, so a copy destroyed first dropped the live
// waiter's registration. A compile-time oracle.
TEST(CancellationAwaiters, AreNeitherCopyableNorMovable) {
    using check_t          = decltype(qb::io::async::check_cancelled(std::declval<const cancellation_token &>()));
    using operation_t      = decltype(std::declval<qb::io::async::cancellable_operation<int> &>().operator co_await());
    using operation_void_t = decltype(std::declval<qb::io::async::cancellable_operation<void> &>().operator co_await());
    using sleep_t          = qb::io::async::cancellable_sleep_awaiter;
    using deadline_t       = qb::io::async::detail::with_deadline_timeout_awaiter;
    static_assert(!std::is_copy_constructible_v<check_t> && !std::is_move_constructible_v<check_t>);
    static_assert(!std::is_copy_assignable_v<check_t> && !std::is_move_assignable_v<check_t>);
    static_assert(!std::is_copy_constructible_v<operation_t> && !std::is_move_constructible_v<operation_t>);
    static_assert(!std::is_copy_assignable_v<operation_t> && !std::is_move_assignable_v<operation_t>);
    static_assert(!std::is_copy_constructible_v<operation_void_t> && !std::is_move_constructible_v<operation_void_t>);
    static_assert(!std::is_copy_assignable_v<operation_void_t> && !std::is_move_assignable_v<operation_void_t>);
    static_assert(!std::is_copy_constructible_v<sleep_t> && !std::is_move_constructible_v<sleep_t>);
    static_assert(!std::is_copy_assignable_v<sleep_t> && !std::is_move_assignable_v<sleep_t>);
    static_assert(!std::is_copy_constructible_v<deadline_t> && !std::is_move_constructible_v<deadline_t>);
    static_assert(!std::is_copy_assignable_v<deadline_t> && !std::is_move_assignable_v<deadline_t>);
}
