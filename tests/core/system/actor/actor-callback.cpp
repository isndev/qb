/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/actor/actor-callback.cpp
 * @brief `ICallback` periodic ticking — register / fire-exact-quota / unregister-stops-firing, and
 *        the `LoopEvent` payload contract.
 *
 * `qb::ICallback` lets an actor receive a `LoopEvent` once per event-loop pass while it is
 * registered (`registerCallback`). This suite pins, on a real `qb::Main`:
 *   - a never-registered actor receives ZERO ticks (and the engine still drains);
 *   - a registered actor receives EXACTLY its quota of ticks before self-killing (its tick count is
 *     mirrored to a post-`join()` atom AND its destructor asserts the same — dual oracle);
 *   - `unregisterCallback()` actually STOPS the ticks: after the actor unregisters mid-run, NOT ONE
 *     further `LoopEvent` fires. The removal is async (it routes an `UnregisterCallbackEvent` to
 *     self) so we drive the proof event-deterministically: the unregistering tick records the count
 *     and self-`push`es a `StopProbe`. The worker loop processes mailbox events (the
 *     UnregisterCallbackEvent → callback removed) BEFORE the per-pass callback dispatch, so by the
 *     time `StopProbe` lands the callback is gone — the final count therefore EQUALS the
 *     count-at-unregister, with no slack. (See VirtualCore.cpp __workflow__: __receive__ precedes
 *     the callback snapshot dispatch.)
 *   - `LoopEvent` carries a coherent context: `now == Actor::time()` and non-zero, `iteration`
 *     strictly monotonic across passes.
 *   - the removal of a ticking actor reads its own entry whatever the number of ticking actors, and
 *     leaves the others ticking in the order it left them -- the last moved into the removed one's
 *     place -- whether it withdrew from its own tick, was killed by another's or by itself (Huly QB-1284);
 *   - the callbacks behind a kill, or behind an admission taken back, are each given their one tick of the pass;
 *   - `qb::io::async::detail::current_run()` names one run of the program's code: one event, one tick callback, one
 *     event replayed at an activation, each different from the next, by the same actor or another; and no two actors
 *     share one: the handlers of one broadcast, the constructors and the `onInit()` of the actors an engine starts with,
 *     the frames and the actors one pass destroys, the actors a core that ends destroys (Huly QB-1284).
 *
 * No wall-clock oracle: every actor self-terminates on a counter / control event, the ctest TIMEOUT
 * is the only backstop. Every in-actor outcome is mirrored to a process-global atom asserted after
 * `join()` so a never-scheduled actor cannot let a case pass vacuously.
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <qb/actor.h>
#include <qb/io/async.h>
#include <qb/main.h>
#include <qb/system/container/unordered_map.h>

namespace {

// ---------------------------------------------------------------------------
// Case 1+2: quota ticking + never-registered. Atoms mirror the in-actor counts.
// ---------------------------------------------------------------------------
std::atomic<std::uint64_t> g_quota_ticks{0};       // ticks observed by the quota actor
std::atomic<bool>          g_quota_dtor_ok{false}; // dtor saw count == quota
std::atomic<std::uint64_t> g_never_ticks{0};       // ticks observed by the never-registered actor

class QuotaCallbackActor final
    : public qb::Actor
    , public qb::ICallback {
    const std::uint64_t _max_loop;
    std::uint64_t       _count_loop = 0;

public:
    QuotaCallbackActor() = delete;
    explicit QuotaCallbackActor(std::uint64_t const max_loop)
        : _max_loop(max_loop) {
        if (_max_loop)
            registerCallback(*this);
        else
            kill(); // never registered → must never tick
    }

    ~QuotaCallbackActor() final {
        if (_max_loop) {
            EXPECT_EQ(_count_loop, _max_loop);
            if (_count_loop == _max_loop)
                g_quota_dtor_ok.store(true);
        }
    }

    void
    on(qb::LoopEvent const &) final {
        if (_max_loop)
            g_quota_ticks.store(++_count_loop, std::memory_order_relaxed);
        else
            g_never_ticks.fetch_add(1, std::memory_order_relaxed); // must stay 0
        if (_count_loop >= _max_loop)
            kill();
    }
};

TEST(CallbackActor, UnregisteredActorNeverFires) {
    g_never_ticks.store(0);
    qb::Main main;
    main.addActor<QuotaCallbackActor>(0, 0); // kills in ctor, never registers
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_EQ(g_never_ticks.load(), 0u) << "a never-registered actor must receive no LoopEvent";
}

TEST(CallbackActor, RegisteredCallbackFiresExactQuota) {
    constexpr std::uint64_t kQuota = 1000;
    g_quota_ticks.store(0);
    g_quota_dtor_ok.store(false);

    qb::Main main;
    main.addActor<QuotaCallbackActor>(0, kQuota);
    main.start(false);
    main.join();

    EXPECT_FALSE(main.hasError());
    EXPECT_EQ(g_quota_ticks.load(), kQuota) << "the callback must fire exactly its quota of ticks";
    EXPECT_TRUE(g_quota_dtor_ok.load()) << "the destructor oracle must have confirmed the same count";
}

// ---------------------------------------------------------------------------
// Case 3: unregisterCallback() actually stops the ticks (no further LoopEvent).
// ---------------------------------------------------------------------------
namespace {
std::atomic<std::uint64_t> g_unreg_total{0};         // total ticks the actor ever saw
std::atomic<std::uint64_t> g_unreg_at_unregister{0}; // tick count captured at unregister
std::atomic<bool>          g_unreg_stop_seen{false}; // the post-unregister control event landed
} // namespace

class UnregisterActor final
    : public qb::Actor
    , public qb::ICallback {
    static constexpr std::uint64_t kUnregisterAt = 50;
    std::uint64_t                  _ticks        = 0;

    struct StopProbe : public qb::Event {};
    unsigned _settle = 0;

public:
    qb::io::async::task<bool>
    onInit() final {
        registerEvent<StopProbe>(*this);
        registerCallback(*this);
        co_return true;
    }

    void
    on(qb::LoopEvent const &) final {
        ++_ticks;
        g_unreg_total.store(_ticks, std::memory_order_relaxed);
        if (_ticks == kUnregisterAt) {
            g_unreg_at_unregister.store(_ticks, std::memory_order_relaxed);
            unregisterCallback();  // async: routes UnregisterCallbackEvent to self
            push<StopProbe>(id()); // processed AFTER the unregister event (FIFO mailbox)
        }
    }

    void
    on(StopProbe const &) {
        // By now the UnregisterCallbackEvent has been processed (it preceded us in the mailbox and
        // mailbox events are drained before the callback dispatch), so the callback is gone.
        g_unreg_stop_seen.store(true);
        if (++_settle < 3) {
            push<StopProbe>(id());
            return; // remain alive across later callback phases
        }
        kill();
    }
};

TEST(CallbackActor, UnregisterStopsCallbackFiring) {
    g_unreg_total.store(0);
    g_unreg_at_unregister.store(0);
    g_unreg_stop_seen.store(false);

    qb::Main main;
    main.addActor<UnregisterActor>(0);
    main.start(false);
    main.join();

    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_unreg_stop_seen.load()) << "the post-unregister control event must have landed";
    EXPECT_EQ(g_unreg_at_unregister.load(), 50u) << "the actor must have unregistered at tick 50";
    // The load-bearing assertion: NO tick fired after unregister — the total equals the count we
    // captured the instant we unregistered.
    EXPECT_EQ(g_unreg_total.load(), g_unreg_at_unregister.load()) << "no LoopEvent may fire after unregisterCallback() takes effect";
}

// ---------------------------------------------------------------------------
// Case 4: LoopEvent payload — now == Actor::time() (non-zero), iteration strictly monotonic.
// ---------------------------------------------------------------------------
namespace {
std::atomic<bool> g_now_matches_time{true};
std::atomic<bool> g_now_nonzero{true};
std::atomic<bool> g_iteration_monotonic{true};
std::atomic<int>  g_loop_ticks{0};
} // namespace

class LoopEventActor final
    : public qb::Actor
    , public qb::ICallback {
    std::uint64_t _prev_iter = 0;
    bool          _first     = true;

public:
    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this);
        co_return true;
    }

    void
    on(qb::LoopEvent const &loop) final {
        if (loop.now != time()) // same cached timestamp as Actor::time()
            g_now_matches_time.store(false);
        if (loop.now == 0)
            g_now_nonzero.store(false);
        if (!_first && loop.iteration <= _prev_iter)
            g_iteration_monotonic.store(false);
        _first     = false;
        _prev_iter = loop.iteration;
        if (g_loop_ticks.fetch_add(1) + 1 >= 25) {
            unregisterCallback();
            kill();
        }
    }
};

TEST(CallbackActor, LoopEventCarriesLoopContext) {
    g_now_matches_time.store(true);
    g_now_nonzero.store(true);
    g_iteration_monotonic.store(true);
    g_loop_ticks.store(0);

    qb::Main main;
    main.addActor<LoopEventActor>(0);
    main.start(false);
    main.join();

    EXPECT_FALSE(main.hasError());
    EXPECT_GE(g_loop_ticks.load(), 25);
    EXPECT_TRUE(g_now_matches_time.load());    // LoopEvent.now == time()
    EXPECT_TRUE(g_now_nonzero.load());         // a real wall-clock timestamp
    EXPECT_TRUE(g_iteration_monotonic.load()); // iteration strictly increases per pass
}

} // namespace

// ---------------------------------------------------------------------------
// Case 5: the removal of a ticking actor (Huly QB-1284). Its step, `qb::detail::erase_ticking`, finds the
// removed entry by the position the core recorded for it and moves the last entry into its place: what it
// reads does not grow with the number of ticking actors, and the others tick in the order that move leaves.
// ---------------------------------------------------------------------------
namespace actor_callback_removal_test {

/// What the step read: the ids it hashed or compared, and the entries it copied.
struct Reads {
    std::uint64_t ids     = 0;
    std::uint64_t entries = 0;
};
Reads g_reads;

/// An actor id whose every comparison is counted.
struct CountedId {
    std::uint64_t value = 0;

    friend bool
    operator==(CountedId const &a, CountedId const &b) noexcept {
        ++g_reads.ids;
        return a.value == b.value;
    }
};

/// An entry of the list (`VirtualCore::CallbackEntry` keeps its actor's id under the same name), its copies counted.
struct CountedEntry {
    CountedId id;

    explicit CountedEntry(CountedId const i) noexcept
        : id(i) {}
    CountedEntry(CountedEntry const &other) noexcept
        : id(other.id) {
        ++g_reads.entries;
    }
    CountedEntry &
    operator=(CountedEntry const &other) noexcept {
        id = other.id;
        ++g_reads.entries;
        return *this;
    }
};

} // namespace actor_callback_removal_test

template <>
struct std::hash<actor_callback_removal_test::CountedId> {
    std::size_t
    operator()(actor_callback_removal_test::CountedId const &id) const noexcept {
        ++actor_callback_removal_test::g_reads.ids;
        return std::hash<std::uint64_t>{}(id.value);
    }
};

namespace actor_callback_removal_test {

/// A core's list of ticking actors and the positions it records, built as `registerCallback()` builds them.
struct TickList {
    std::vector<CountedEntry>                 list;
    qb::unordered_map<CountedId, std::size_t> at;

    explicit TickList(std::uint64_t const n) {
        for (std::uint64_t i = 1; i <= n; ++i)
            if (at.insert({CountedId{i}, list.size()}).second)
                list.push_back(CountedEntry{CountedId{i}});
    }
    [[nodiscard]] std::vector<std::uint64_t>
    ids() const {
        std::vector<std::uint64_t> out;
        for (auto const &e : list)
            out.push_back(e.id.value);
        return out;
    }
};

/// What N removals read, the most one of them read included.
struct Cost {
    std::uint64_t total = 0;
    std::uint64_t most  = 0;
};

Cost
remove_all(std::uint64_t const n, bool const newest_first) {
    TickList t(n);
    Cost     cost;
    for (std::uint64_t k = 1; k <= n; ++k) {
        const CountedId id{newest_first ? n + 1 - k : k};
        g_reads           = {};
        const bool erased = qb::detail::erase_ticking(t.list, t.at, id);
        const auto read   = g_reads.ids + g_reads.entries;
        EXPECT_TRUE(erased);
        cost.total += read;
        cost.most = std::max(cost.most, read);
    }
    EXPECT_TRUE(t.list.empty());
    EXPECT_TRUE(t.at.empty());
    return cost;
}

// No clock: the case counts what the step reads. 1 000 and 16 000 ticking actors, all removed in one reap, oldest
// or newest first: each removal reads a few ids and copies one entry at most, the same at both sizes -- the search it
// replaced read every entry ahead of the removed one (up to 16 000 for one removal, 64 008 000 in all).
TEST(TickingActors, ARemovalReadsItsOwnEntryWhateverTheNumberOfTickingActors) {
    constexpr std::uint64_t kMostPerRemoval = 16; // two lookups, an erase and one copy, with room for a collision chain
    for (const std::uint64_t n : {std::uint64_t{1000}, std::uint64_t{16000}}) {
        for (const bool newest_first : {false, true}) {
            const Cost cost = remove_all(n, newest_first);
            std::printf("        [%llu ticking, %s first] %llu reads in all, at most %llu in one removal\n", static_cast<unsigned long long>(n),
                        newest_first ? "newest" : "oldest", static_cast<unsigned long long>(cost.total),
                        static_cast<unsigned long long>(cost.most));
            EXPECT_LE(cost.most, kMostPerRemoval) << n << " ticking actors: one removal read more than its own entry";
            EXPECT_LE(cost.total, kMostPerRemoval * n) << n << " ticking actors";
        }
    }
}

// The order the others are left in, against the rule restated naively: the last entry in the removed one's place,
// every other where it was -- the order the search left. 64 removals in a seeded order: a position recorded wrongly
// shows as a wrong entry removed later. An id without an entry, removed or never there, changes nothing.
TEST(TickingActors, ARemovalMovesTheLastEntryIntoItsPlace) {
    constexpr std::uint64_t    kN = 64;
    TickList                   t(kN);
    std::vector<std::uint64_t> model = t.ids();
    std::uint64_t              seed  = 0x9e3779b97f4a7c15ull;
    while (!model.empty()) {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        const std::uint64_t victim = model[seed % model.size()];
        const auto          hole   = static_cast<std::size_t>(std::find(model.begin(), model.end(), victim) - model.begin());
        model[hole]                = model.back();
        model.pop_back();
        ASSERT_TRUE(qb::detail::erase_ticking(t.list, t.at, CountedId{victim}));
        ASSERT_EQ(t.ids(), model) << "after the removal of " << victim;
        EXPECT_FALSE(qb::detail::erase_ticking(t.list, t.at, CountedId{victim})) << "removed twice";
        EXPECT_EQ(t.ids(), model);
    }
    EXPECT_FALSE(qb::detail::erase_ticking(t.list, t.at, CountedId{kN + 1})) << "an id that never ticked";
}

// On a core: five ticking actors, removed from their own tick, by another's during the walk, and by a kill reaped at
// the end of the pass. Each pass after a removal ticks the others in the order the move leaves (the conductor, first,
// never moves). The trace is written on the core's thread and read after join().
std::vector<std::vector<int>> g_trace; ///< per pass of the conductor, the tags that ticked, in their order
int                           g_pass = 0;

class Ticker final
    : public qb::Actor
    , public qb::ICallback {
    int _tag;

public:
    explicit Ticker(int const tag)
        : _tag(tag) {}
    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) final {
        g_trace[static_cast<std::size_t>(g_pass)].push_back(_tag);
        if (_tag == 1 && g_pass == 2)
            unregisterCallback(); // from its own tick: gone from the list at the next pass's receive
        if (_tag == 3 && g_pass == 6)
            kill(); // from its own tick, after it ticked: removed at this pass's reap
    }
};

class Conductor final
    : public qb::Actor
    , public qb::ICallback {
    std::array<qb::RefActorHandle<Ticker>, 4> _tickers{};

public:
    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this); // first in the list, never moved: it ticks first in every pass
        for (int tag = 1; tag <= 4; ++tag)
            _tickers[static_cast<std::size_t>(tag - 1)] = addRefHandle<Ticker>(tag);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) final {
        ++g_pass;
        g_trace.emplace_back();
        if (g_pass == 4) {
            if (auto *t4 = _tickers[3].get())
                t4->kill(); // by another's tick, during the walk: skipped in this pass, removed at its reap
        } else if (g_pass == 8) {
            for (auto &t : _tickers)
                if (auto *alive = t.get())
                    alive->kill();
            kill();
        }
    }
};

TEST(TickingActors, TheOthersTickInTheOrderTheRemovalLeaves) {
    g_trace.assign(1, {});
    g_pass = 0;
    {
        qb::Main main;
        main.addActor<Conductor>(0);
        main.start(false);
        main.join();
        EXPECT_FALSE(main.hasError());
    }
    std::vector<std::vector<int>> passes;
    for (std::size_t p = 1; p <= 8 && p < g_trace.size(); ++p)
        passes.push_back(g_trace[p]);
    const std::vector<std::vector<int>> expected{
        {1, 2, 3, 4}, // 1
        {1, 2, 3, 4}, // 2: ticker 1 withdraws its callback from its tick
        {4, 2, 3},    // 3: removed at the receive -- the last, 4, took its place
        {2, 3},       // 4: 4 killed by the conductor's tick, earlier in the walk: skipped
        {3, 2},       // 5: removed at the reap -- the last, 3, took its place
        {3, 2},       // 6: 3 kills itself from its tick
        {2},          // 7
        {},           // 8: the conductor's tick, first, ends the rest before they tick
    };
    EXPECT_EQ(passes, expected);
}

} // namespace actor_callback_removal_test

// ---------------------------------------------------------------------------
// A tick phase in which actors end: every callback behind the one that ended them has its tick, or none.
// ---------------------------------------------------------------------------
namespace tick_phase_kill_test {

std::vector<int> g_ticked; // the tags ticked in the pass that kills

class Refused final : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        co_return false; // its admission is taken back in the tick that asked for it: no actor ends in this pass
    }
};

/// Ticks once in the pass, by its tag; the tags in `victims` it kills in its tick, itself included.
class Ticker final
    : public qb::Actor
    , public qb::ICallback {
    int const                                      _tag;
    std::vector<int> const                         _victims;
    std::vector<qb::RefActorHandle<Ticker>> const &_all;
    int const                                      _refused; // admissions refused in its tick, before its kills

public:
    Ticker(int const tag, std::vector<int> victims, std::vector<qb::RefActorHandle<Ticker>> const &all, int const refused)
        : _tag(tag)
        , _victims(std::move(victims))
        , _all(all)
        , _refused(refused) {}
    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) final {
        g_ticked.push_back(_tag);
        for (int i = 0; i < _refused; ++i)
            EXPECT_EQ(addRefHandle<Refused>().get(), nullptr);
        for (int const victim : _victims)
            if (Ticker *const alive = _all[static_cast<std::size_t>(victim)].get())
                alive->kill();
    }
};

struct Plan {
    char const      *what;
    int              killer;
    std::vector<int> victims;
    int              refused;
    std::vector<int> ticked;
};

class Owner final
    : public qb::Actor
    , public qb::ICallback {
    Plan const                             &_plan;
    std::vector<qb::RefActorHandle<Ticker>> _all;

public:
    explicit Owner(Plan const &plan)
        : _plan(plan) {}
    qb::io::async::task<bool>
    onInit() override {
        for (int tag = 0; tag < 5; ++tag)
            _all.push_back(addRefHandle<Ticker>(tag, tag == _plan.killer ? _plan.victims : std::vector<int>{}, _all,
                                                tag == _plan.killer ? _plan.refused : 0));
        registerCallback(*this); // the last of the list: the one pass is over once it ticks
        co_return true;
    }
    void
    on(qb::LoopEvent const &) final {
        for (auto const &ticker : _all)
            if (Ticker *const alive = ticker.get())
                alive->kill();
        kill();
    }
};

TEST(TickingActors, ACallbackBehindAKillHasItsTickUnlessItsActorIsTheOneKilled) {
    const std::vector<Plan> plans{
        {"nobody ends", 2, {}, 0, {0, 1, 2, 3, 4}},
        {"the first ends itself", 0, {0}, 0, {0, 1, 2, 3, 4}},
        {"the last ends itself", 4, {4}, 0, {0, 1, 2, 3, 4}},
        {"one ends the one before", 2, {1}, 0, {0, 1, 2, 3, 4}},
        {"one ends the next", 2, {3}, 0, {0, 1, 2, 4}},
        {"one ends the last", 2, {4}, 0, {0, 1, 2, 3}},
        {"one ends all, itself in the middle", 1, {4, 1, 0, 3, 2}, 0, {0, 1}},
        {"an admission is taken back", 1, {}, 1, {0, 1, 2, 3, 4}},
        {"two admissions are taken back, then one ends the one after the next", 1, {3}, 2, {0, 1, 2, 4}},
    };
    for (Plan const &plan : plans) {
        SCOPED_TRACE(plan.what);
        g_ticked.clear();
        qb::Main main;
        main.addActor<Owner>(0, std::cref(plan));
        main.start(false);
        main.join();
        EXPECT_FALSE(main.hasError());
        EXPECT_EQ(g_ticked, plan.ticked);
    }
}

} // namespace tick_phase_kill_test

// ---------------------------------------------------------------------------
// What a module reads of the core to tell one run of the program's code from the next.
// ---------------------------------------------------------------------------
namespace run_mark_test {

using qb::io::async::detail::current_run;
using qb::io::async::detail::run_mark;

struct Step {
    std::string   who, what;
    std::uint64_t pass;
    run_mark      begun, ended;
};
std::vector<Step> g_steps;

struct Go : qb::Event {
    int n;
    explicit Go(int const value)
        : n(value) {}
};

/// Notes each run of its own code, the mark read at its beginning and at its end, with a push and a send in between.
class Noting
    : public qb::Actor
    , public qb::ICallback {
    std::string const _who;

protected:
    template <typename Body>
    void
    note(std::string what, Body &&body) {
        Step step{_who, std::move(what), getCoreStats().loop_passes, current_run(), {}};
        body();
        step.ended = current_run();
        g_steps.push_back(std::move(step));
    }
    void
    note(std::string what) {
        note(std::move(what), [] {});
    }

public:
    explicit Noting(std::string who)
        : _who(std::move(who)) {
        note("built");
    }
    ~Noting() override {
        note("destroyed");
    }
    void
    on(qb::LoopEvent const &) override {
        note("tick");
    }
    void
    on(Go const &go) {
        note("event " + std::to_string(go.n));
    }
};

/// Suspended in its `onInit()` until the first actor lets it go: what was sent to it meanwhile is replayed.
class Late final : public Noting {
    qb::io::async::async_event &_go;

public:
    explicit Late(qb::io::async::async_event &go)
        : Noting("late")
        , _go(go) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Go>(*this);
        note("onInit, first part");
        co_await _go.wait();
        registerCallback(*this);
        co_return true;
    }
};

class First final : public Noting {
    qb::io::async::async_event _go;
    qb::RefActorHandle<Late>   _late;
    int                        _ticks = 0;

public:
    using Noting::on;
    First()
        : Noting("first") {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Go>(*this);
        registerCallback(*this);
        note("onInit, first part");
        _late = addRefHandle<Late>(_go);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) final {
        note("tick", [this] {
            switch (++_ticks) {
                case 1:
                    push<Go>(id(), 1); // both received by the next pass, whose loop has nothing to run before them
                    push<Go>(id(), 2);
                    push<Go>(_late.id(), 1); // stashed
                    push<Go>(_late.id(), 2);
                    break;
                case 2:
                    _go.set();
                    break;
                case 5:
                    if (Late *const late = _late.get())
                        late->kill();
                    kill();
                    break;
                default:
                    push<Go>(id(), 2 + _ticks);
            }
        });
    }
};

TEST(CurrentRun, NamesOneEventOneTickOrOneReplayedEventAndNoTwoOfThem) {
    g_steps.clear();
    {
        qb::Main main;
        main.addActor<First>(0);
        main.start(false);
        main.join();
        EXPECT_FALSE(main.hasError());
    }
    std::string trace;
    for (Step const &step : g_steps)
        trace += "[pass " + std::to_string(step.pass) + "] " + step.who + ": " + step.what + '\n';
    SCOPED_TRACE(trace);

    auto const count = [](char const *const who, std::string const &what) {
        return std::count_if(g_steps.begin(), g_steps.end(), [&](Step const &s) { return s.who == who && s.what == what; });
    };
    EXPECT_EQ(count("first", "tick"), 5);
    EXPECT_EQ(count("late", "event 1"), 1);
    EXPECT_EQ(count("late", "event 2"), 1);
    EXPECT_GE(count("late", "tick"), 1);
    auto const after = [](std::string const &what, std::string const &next) { // of the first actor, one right after the other
        for (std::size_t i = 1; i < g_steps.size(); ++i)
            if (g_steps[i - 1].who == "first" && g_steps[i].who == "first" && g_steps[i - 1].what == what && g_steps[i].what == next)
                return true;
        return false;
    };
    EXPECT_TRUE(after("tick", "event 1"));    // the pass begins with the events
    EXPECT_TRUE(after("event 1", "event 2")); // two events of one pass
    EXPECT_TRUE(after("event 2", "tick"));    // the last event of a pass, then its tick

    for (std::size_t i = 0; i < g_steps.size(); ++i) {
        EXPECT_TRUE(g_steps[i].begun == g_steps[i].ended) << i << ": one run, one mark";
        for (std::size_t j = 0; j < i; ++j) {
            if (g_steps[i].who == "late" && g_steps[i].what == "built" && g_steps[j].what == "onInit, first part") {
                EXPECT_TRUE(g_steps[i].begun == g_steps[j].begun) << "a constructor is part of the run that adds the actor";
                continue;
            }
            EXPECT_FALSE(g_steps[i].begun == g_steps[j].begun) << j << " and " << i << ": two runs";
        }
    }
}

/// Notes as well what a signal's broadcast has it do -- a default event, which the core fans out itself -- and may kill another as it dies.
class Peer : public Noting {
    qb::Actor *const _last_wish;

public:
    using Noting::on;
    explicit Peer(std::string who, qb::Actor *const last_wish = nullptr)
        : Noting(std::move(who))
        , _last_wish(last_wish) {}
    ~Peer() override {
        if (_last_wish != nullptr)
            _last_wish->kill();
    }
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Go>(*this);
        registerEvent<qb::SignalEvent>(*this);
        registerCallback(*this);
        note("onInit, first part");
        co_return true;
    }
    void
    on(qb::SignalEvent const &) {
        note("signal");
    }
};

/// Awaits, then succeeds or fails: a parameter of its onInit()'s coroutine notes the frame's end, and it its own.
class Awaiting final : public Noting {
    bool const _well;
    struct Parameter {
        Awaiting *owner;
        explicit Parameter(Awaiting *const actor)
            : owner(actor) {}
        Parameter(Parameter &&other) noexcept
            : owner(std::exchange(other.owner, nullptr)) {}
        ~Parameter() {
            if (owner != nullptr)
                owner->note("frame dies");
        }
    };
    qb::io::async::task<bool>
    init(Parameter) {
        co_await context().cancellation_point();
        co_return _well;
    }

public:
    Awaiting(std::string who, bool const well)
        : Noting(std::move(who))
        , _well(well) {}
    qb::io::async::task<bool>
    onInit() override {
        return init(Parameter{this});
    }
};

class Conductor final : public Noting {
    int   _ticks = 0;
    Peer *_doomed[4]{};

public:
    using Noting::on;
    Conductor()
        : Noting("conductor") {}
    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this);
        note("onInit, first part");
        co_return true;
    }
    void
    on(qb::LoopEvent const &) final {
        note("tick", [this] {
            switch (++_ticks) {
                case 1:
                    broadcast<Go>(1);
                    push<qb::SignalEvent>(qb::BroadcastId(0)).signum = 0;
                    broadcast<Go>(2);
                    break;
                case 3:
                    for (auto const &[who, well] : {std::pair{"well 1", true}, {"well 2", true}, {"failing 1", false}, {"failing 2", false}})
                        (void) addRefActor<Awaiting>(who, well);
                    break;
                case 6: // three generations and one beside them, one reap; the peers' callbacks of this pass come after the kills
                    for (int i = 0; i < 3; ++i)
                        _doomed[i] = addRefActor<Peer>("doomed " + std::to_string(i), i == 0 ? nullptr : _doomed[i - 1]).get();
                    _doomed[3] = addRefActor<Peer>("doomed 3").get();
                    _doomed[2]->kill();
                    _doomed[3]->kill();
                    break;
                case 8:
                    throw std::runtime_error("the core ends here, its actors alive");
                default:
                    break;
            }
        });
    }
};

TEST(CurrentRun, NeverGivesTwoActorsOneMark) {
    g_steps.clear();
    {
        qb::Main main;
        main.addActor<Conductor>(0); // the first to tick
        main.addActor<Peer>(0, "peer 1");
        main.addActor<Peer>(0, "peer 2");
        main.addActor<Peer>(0, "peer 3");
        main.start(false);
        main.join();
        EXPECT_TRUE(main.hasError()); // what its last tick throws
    }
    std::string trace;
    for (Step const &step : g_steps)
        trace += "[pass " + std::to_string(step.pass) + "] " + step.who + ": " + step.what + '\n';
    SCOPED_TRACE(trace);

    auto const count = [](std::string const &what, auto const &whose) {
        return std::count_if(g_steps.begin(), g_steps.end(), [&](Step const &s) { return s.what == what && whose(s); });
    };
    auto const by = [](char const *const prefix) {
        return [prefix](Step const &s) {
            return s.who.starts_with(prefix);
        };
    };
    ASSERT_EQ(count("built", by("peer")), 3);
    ASSERT_EQ(count("onInit, first part", by("peer")), 3);
    ASSERT_EQ(count("event 1", by("peer")), 3);
    ASSERT_EQ(count("signal", by("peer")), 3);
    ASSERT_EQ(count("event 2", by("peer")), 3);
    ASSERT_EQ(count("frame dies", by("well")), 2);
    ASSERT_EQ(count("frame dies", by("failing")), 2);
    ASSERT_EQ(count("destroyed", by("failing")), 2);
    ASSERT_EQ(count("destroyed", by("doomed")), 4);
    ASSERT_EQ(count("destroyed", by("peer")), 3);
    auto const doomed = std::find_if(g_steps.begin(), g_steps.end(), by("doomed"));
    ASSERT_EQ(count("tick", [&](Step const &s) { return s.who.starts_with("peer") && s.pass == doomed->pass; }), 3);

    for (std::size_t i = 0; i < g_steps.size(); ++i) {
        EXPECT_TRUE(g_steps[i].begun == g_steps[i].ended) << i << ", " << g_steps[i].who << ": one run, one mark";
        for (std::size_t j = 0; j < i; ++j) {
            if (g_steps[i].who == g_steps[j].who)
                continue;
            if (g_steps[i].pass != 0 && (g_steps[i].what == "built" || g_steps[j].what == "built"))
                continue; // a constructor is part of the run that adds the actor
            EXPECT_FALSE(g_steps[i].begun == g_steps[j].begun)
                << g_steps[j].who << ", " << g_steps[j].what << ", and " << g_steps[i].who << ", " << g_steps[i].what << ": two runs";
        }
    }
}

TEST(CurrentRun, OffACoreEveryMarkIsTheSame) {
    EXPECT_EQ(qb::io::async::detail::thread_loop().core_runs, nullptr);
    const run_mark mark = current_run();
    EXPECT_TRUE(mark == run_mark{});
    int ran = 0;
    qb::io::async::defer([&ran] { ++ran; });
    qb::io::async::run(EVRUN_NOWAIT);
    EXPECT_EQ(ran, 1);
    EXPECT_TRUE(current_run() == mark);
}

} // namespace run_mark_test
