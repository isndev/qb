/**
 * @file qb/tests/core/system/coroutine/ask-deadlines.cpp
 * @brief Request timeouts without a libev timer (Huly QB-189): the per-core deadlines.
 *
 * A timed `ask` (and `ask_stream::next()`, `ping`, `require`) used to arm an `ev_timer`, which
 * kept the io loop's active count above zero for the whole wait, so every pass of the core ran
 * `ev_run` for the one request in flight. The deadline lives in the core's own clock now: an
 * intrusive node of the core's deadlines, checked by the pass against a coarse clock first and
 * against the precise one only within a scheduler tick of the earliest deadline. These cases pin
 * the contract in both directions -- what fires, when, in which order, and that the loop is NOT
 * involved -- rather than only that a timeout still throws.
 *
 * Wall-clock bounds are LOOSE on purpose. `ctest -j` runs these beside a dozen other engines whose
 * core 0 is pinned to CPU 0 by default (`CoreInitializer` affinity), so a thread woken from a park
 * can wait tens of milliseconds for that CPU: the Windows gate measured a 30 ms deadline fire at
 * 97 and 187 ms under that contention, and 30.3 in isolation. Every engine here therefore runs
 * unpinned, a bound is set where the MECHANISM failing would land (a park that outlives the
 * deadline runs for the whole latency, so the latency is seconds and the bound a fraction of it),
 * and the exact figure is printed for the eye. Precision is asserted where the host cannot
 * interfere: in PASSES, on the busy core.
 *
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0. See LICENSE for details.
 */

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>
#include <gtest/gtest.h>
#include <qb/actor.h>
#include <qb/core/detail/deadline_order.h>
#include <qb/core/patterns.h>
#include <qb/io/async.h>
#include <qb/io/async/coroutine.h>
#include <qb/main.h>

#include "../../shared/AskResponders.h"

using namespace qb;
using namespace std::chrono_literals;
using qb::test::Market;
using qb::test::Ping;
using qb::test::SilentMarket;

namespace ask_deadlines_test {

std::atomic<int>           g_timeouts{0};
std::atomic<int>           g_replies{0};
std::atomic<int>           g_cancels{0};
std::atomic<int>           g_max_active_watchers{0};    ///< the loop's referenced active count, max seen while waiting
std::atomic<int>           g_armed_while_waiting{-1};   ///< `deadlines_armed()` observed from the pass callback
std::atomic<int>           g_armed_after{-1};           ///< `deadlines_armed()` right after the awaited ask resumed
std::atomic<long long>     g_fire_delay_us{-1};         ///< arm -> timeout_error, microseconds
std::atomic<std::uint64_t> g_deadline_at_ns{0};         ///< no earlier than the busy ask's deadline, `mono_now()` epoch
std::atomic<int>           g_ticks_after_deadline{0};   ///< busy passes that ran after the deadline and before the timeout
std::atomic<std::uint64_t> g_wait_ticks{0};             ///< busy passes from the arm to the timeout
std::atomic<int>           g_idle_passes{0};            ///< passes with no tick, from the arm to the first tick after the timeout
std::atomic<bool>          g_tick_after_timeout{false}; ///< the chain was still ticking when the deadline fired
std::atomic<std::uint64_t> g_arm_t0_ns{0};              ///< the busy ask's `t0`, `mono_now()` epoch
std::atomic<std::uint64_t> g_first_tick_ns{0};          ///< the first tick after the arm, `mono_now()` epoch
std::atomic<int>           g_order[3]{{0}, {0}, {0}};
std::atomic<int>           g_order_n{0};
std::array<int, 3>         g_expected_order{};

void
reset() {
    g_timeouts             = 0;
    g_replies              = 0;
    g_cancels              = 0;
    g_max_active_watchers  = 0;
    g_armed_while_waiting  = -1;
    g_armed_after          = -1;
    g_fire_delay_us        = -1;
    g_deadline_at_ns       = 0;
    g_ticks_after_deadline = 0;
    g_wait_ticks           = 0;
    g_idle_passes          = 0;
    g_tick_after_timeout   = false;
    g_arm_t0_ns            = 0;
    g_first_tick_ns        = 0;
    g_order_n              = 0;
}

struct Done : public qb::Event {};

/// Every engine here runs its core unpinned (see the file header).
static void
unpin(qb::Main &main) {
    main.core(0).setAffinity(qb::CoreIdSet{qb::NoAffinity});
}

/// Watches the loop from the pass: is any watcher referenced while a timed ask is pending?
class LoopWatcher
    : public qb::Actor
    , public qb::ICallback {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this);
        co_return true;
    }
    void
    on(const qb::LoopEvent &) override {
        const int active = qb::io::async::listener::current.loop().active_count();
        int       seen   = g_max_active_watchers.load();
        while (active > seen && !g_max_active_watchers.compare_exchange_weak(seen, active)) {
        }
        if (qb::detail::deadlines_armed())
            g_armed_while_waiting = 1;
    }
};

// ---------------------------------------------------------------------------
// 1. A timeout fires with NO libev watcher active, and the list is empty again afterwards.
// ---------------------------------------------------------------------------
class TimeoutNoWatcher : public qb::Actor {
    qb::ActorId _market;

public:
    explicit TimeoutNoWatcher(qb::ActorId m)
        : _market(m) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ping>(*this);
        registerEvent<Done>(*this);
        auto mkt = _market;
        spawn([mkt](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            const auto t0 = qb::mono_now();
            try {
                co_await qb::ask(ctx, mkt, Ping{1}, 30ms);
            } catch (const qb::io::async::timeout_error &) {
                ++g_timeouts;
                g_fire_delay_us = std::chrono::duration_cast<std::chrono::microseconds>(qb::mono_now() - t0).count();
            }
            g_armed_after = qb::detail::deadlines_armed() ? 1 : 0;
            ctx.push<Done>();
        });
        co_return true;
    }
    void
    on(Ping &e) {
        resolve_ask(e);
    }
    void
    on(const Done &) {
        push<qb::KillEvent>(_market);
        broadcast<qb::KillEvent>();
    }
};

TEST(AskDeadlines, TimeoutFiresWithNoWatcherAndLeavesTheListEmpty) {
    reset();
    qb::Main main;
    unpin(main);
    auto mkt = main.addActor<SilentMarket>(0);
    main.addActor<LoopWatcher>(0);
    main.addActor<TimeoutNoWatcher>(0, mkt);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_EQ(g_timeouts.load(), 1) << "a silent responder must drive the ask to timeout_error";
    EXPECT_EQ(g_armed_while_waiting.load(), 1) << "the pass must have seen the deadline armed while the ask waited";
    EXPECT_EQ(g_armed_after.load(), 0) << "a fired deadline is unlinked: nothing armed once the ask resumed";
    EXPECT_EQ(g_max_active_watchers.load(), 0) << "no libev watcher may back a request timeout: the loop is not run for it";
    std::printf("        [spin] timeout fired %lld us after the arm (deadline 30 ms)\n", static_cast<long long>(g_fire_delay_us.load()));
    EXPECT_GE(g_fire_delay_us.load(), 30'000) << "never early";
    EXPECT_LT(g_fire_delay_us.load(), 20'000'000) << "a spinning core checks every pass; the slack is for a loaded host";
}

// ---------------------------------------------------------------------------
// 2. A reply beats the deadline: the value arrives, the deadline is disarmed on the spot.
// ---------------------------------------------------------------------------
class ReplyBeats : public qb::Actor {
    qb::ActorId _market;

public:
    explicit ReplyBeats(qb::ActorId m)
        : _market(m) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ping>(*this);
        registerEvent<Done>(*this);
        auto mkt = _market;
        spawn([mkt](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            for (int i = 0; i < 1000; ++i) {
                auto r = co_await qb::ask(ctx, mkt, Ping{i}, 60s); // each is answered
                if (r.response == i * 2)
                    ++g_replies;
                if (qb::detail::deadlines_armed())
                    g_armed_after = 1; // a replied ask must leave nothing armed
            }
            if (g_armed_after.load() < 0)
                g_armed_after = 0;
            ctx.push<Done>();
        });
        co_return true;
    }
    void
    on(Ping &e) {
        resolve_ask(e);
    }
    void
    on(const Done &) {
        push<qb::KillEvent>(_market);
        broadcast<qb::KillEvent>();
    }
};

TEST(AskDeadlines, AThousandRepliedAsksArmAndDisarmWithoutTheLoop) {
    reset();
    qb::Main main;
    unpin(main);
    auto mkt = main.addActor<Market>(0);
    main.addActor<LoopWatcher>(0);
    main.addActor<ReplyBeats>(0, mkt);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_EQ(g_replies.load(), 1000);
    EXPECT_EQ(g_armed_after.load(), 0) << "each reply disarms its deadline before the asker resumes";
    EXPECT_EQ(g_max_active_watchers.load(), 0) << "a thousand timed asks, zero watchers";
}

// ---------------------------------------------------------------------------
// 3. Deadlines fire in deadline order, not in arming order.
// ---------------------------------------------------------------------------
class OutOfOrder : public qb::Actor {
    struct Pending {
        qb::detail::request_deadline deadline;
        OutOfOrder                  *owner;
        int                          tag;
    };
    qb::ActorId            _market;
    std::array<Pending, 3> _pending{};

    static void
    fired(void *arg) noexcept {
        auto     &pending = *static_cast<Pending *>(arg);
        const int n       = g_order_n.fetch_add(1);
        if (n < 3)
            g_order[n] = pending.tag;
        if (n == 2)
            pending.owner->push<Done>(pending.owner->id());
    }

public:
    explicit OutOfOrder(qb::ActorId market)
        : _market(market) {}
    ~OutOfOrder() override {
        for (auto &pending : _pending)
            qb::detail::deadline_disarm(pending.deadline);
    }
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Done>(*this);
        const std::array<int, 3>                     tags{30, 10, 20};
        std::array<std::pair<std::uint64_t, int>, 3> expected;
        for (std::size_t i = 0; i < tags.size(); ++i) {
            auto &pending = _pending[i];
            pending.owner = this;
            pending.tag   = tags[i];
            qb::detail::deadline_arm(pending.deadline, std::chrono::milliseconds(tags[i]), &fired, &pending);
            expected[i] = {pending.deadline.at, pending.tag};
        }
        std::stable_sort(expected.begin(), expected.end(), [](auto a, auto b) { return a.first < b.first; });
        for (std::size_t i = 0; i < expected.size(); ++i)
            g_expected_order[i] = expected[i].second;
        co_return true;
    }
    void
    on(const Done &) {
        push<qb::KillEvent>(_market);
        kill();
    }
};

TEST(AskDeadlines, FireInDeadlineOrderNotArmingOrder) {
    reset();
    qb::Main main;
    unpin(main);
    auto mkt = main.addActor<SilentMarket>(0);
    main.addActor<OutOfOrder>(0, mkt);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    ASSERT_EQ(g_order_n.load(), 3);
    for (std::size_t i = 0; i < g_expected_order.size(); ++i)
        EXPECT_EQ(g_order[i].load(), g_expected_order[i]);
}

// ---------------------------------------------------------------------------
// 4. A BUSY core fires on time. Busy in the pass's own sense: an event moves on EVERY pass (the
//    actor re-sends itself a tick from the tick's handler), so the deadline can only be fired by
//    the check at the top of a busy pass -- the coarse clock first, the precise one only once the
//    coarse reading says the earliest deadline may be due. The wait is 150 ms, longer than the
//    coarse tick the pre-check allows for on every platform (20 ms on Linux and Windows, 50 ms on
//    Apple), so for most of it the pre-check returns on the coarse reading alone and must still let
//    the precise read through in time. The tick chain stops itself after 2 s and, if the deadline
//    has not fired by then, ends the run, so a check that never fires is a failed assertion, not a
//    hang.
//
//    "Busy for the whole wait" is MEASURED, in passes (Huly QB-1236): the chain runs before the
//    ask is armed, no pass between the arm and the timeout goes without a tick (the pass index of
//    consecutive ticks never skips one: a chain held back by anything but its own handler), and the
//    chain is still ticking in the pass after the timeout -- the deadline fired on a busy core. A
//    loaded host that deschedules the core's thread runs fewer passes in the wait, not idle ones,
//    so the premise holds however few there are; a floor on the passes counted in a wall-clock
//    window failed under load (5 for a floor of 10 in a 20 ms wait). The other two cases block the
//    core's thread, which is what a deschedule looks like from inside -- for the whole wait, and
//    between the reading the case takes at the arm and the ask's own -- and the verdicts must not
//    move.
// ---------------------------------------------------------------------------
struct Tick : public qb::Event {};

constexpr qb::duration kBusyWait = 150ms; ///< longer than every platform's coarse tick: the pre-check skips for most of it

class BusyAsker : public qb::Actor {
    static constexpr std::uint64_t kTicksBeforeArm = 10; ///< the chain is running before the deadline is armed

    qb::ActorId   _market;
    qb::duration  _stall_in_wait; ///< blocks the core's thread right after the arm, as a deschedule would
    qb::duration  _stall_at_arm;  ///< blocks it between the case's `t0` and the ask's own reading
    qb::mono_time _started{};
    std::uint64_t _ticks        = 0;
    std::uint64_t _last_pass    = 0;
    bool          _tracking     = false; ///< from the arm to the first tick after the timeout
    bool          _stalled      = false;
    bool          _stop_ticking = false;
    /// Armed from the start, never due: a core's first check has no earlier reading to compare the coarse clock with and
    /// reads the precise one, so without it the first check after the arm would not go through the pre-check.
    qb::detail::request_deadline _standing;

public:
    BusyAsker(qb::ActorId m, qb::duration stall_in_wait, qb::duration stall_at_arm)
        : _market(m)
        , _stall_in_wait(stall_in_wait)
        , _stall_at_arm(stall_at_arm) {}
    ~BusyAsker() override {
        qb::detail::deadline_disarm(_standing);
    }
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ping>(*this);
        registerEvent<Done>(*this);
        registerEvent<Tick>(*this);
        qb::detail::deadline_arm(_standing, std::chrono::hours(1), [](void *) noexcept {}, nullptr);
        _started = qb::mono_now();
        push<Tick>(id());
        co_return true;
    }
    void
    on(const Tick &) {
        // ~50 us of work, then the next tick: one event per pass, for the whole wait. Lateness is
        // counted in PASSES, not wall-clock time -- a loaded host can deschedule this thread for
        // milliseconds, and a pass that did not run cannot have fired anything.
        const auto now    = qb::mono_now();
        const auto now_ns = static_cast<std::uint64_t>(now.time_since_epoch().count());
        const auto pass   = getCoreStats().loop_passes;
        if (_tracking) {
            if (pass > _last_pass + 1)
                ++g_idle_passes; // a pass ran without a tick
            if (g_timeouts.load() != 0) {
                g_tick_after_timeout = true;
                _tracking            = false;
            } else {
                ++g_wait_ticks;
                // The first pass after the arm: the ask armed its deadline on its own reading, taken after the
                // case's `t0` and before this one -- `kBusyWait` from now is no earlier than it, so a thread
                // descheduled between the two can only shrink the count below, never inflate it.
                if (g_deadline_at_ns.load() == 0) {
                    g_first_tick_ns  = now_ns;
                    g_deadline_at_ns = now_ns + static_cast<std::uint64_t>(std::chrono::nanoseconds(kBusyWait).count());
                } else if (now_ns >= g_deadline_at_ns.load()) {
                    ++g_ticks_after_deadline;
                }
            }
        }
        _last_pass = pass;

        volatile std::uint64_t x = 0;
        for (int i = 0; i < 20000; ++i)
            x = x * 6364136223846793005ull + 1442695040888963407ull;
        if (++_ticks == kTicksBeforeArm) {
            _tracking = true;
            arm();
        } else if (_tracking && _stall_in_wait > qb::duration::zero() && !_stalled) {
            _stalled = true;
            std::this_thread::sleep_for(_stall_in_wait); // the core's thread off the CPU for the whole wait
        }
        if (!_stop_ticking && now - _started < 30s)
            push<Tick>(id());
        else if (!_stop_ticking && g_timeouts.load() == 0)
            push<Done>(id()); // 30 s and the deadline never fired: end the run, the assertions name it
    }
    void
    on(Ping &e) {
        resolve_ask(e);
    }
    void
    on(const Done &) {
        _stop_ticking = true;
        push<qb::KillEvent>(_market);
        kill();
    }

private:
    void
    arm() {
        auto mkt = _market;
        // `spawn` queues the frame: the next pass runs it (the ask armed) in its loop step, before it receives the Tick.
        spawn([mkt, stall = _stall_at_arm](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            const auto t0 = qb::mono_now();
            g_arm_t0_ns   = static_cast<std::uint64_t>(t0.time_since_epoch().count());
            if (stall > qb::duration::zero())
                std::this_thread::sleep_for(stall); // the core's thread off the CPU before the ask reads its clock
            try {
                co_await qb::ask(ctx, mkt, Ping{1}, kBusyWait);
            } catch (const qb::io::async::timeout_error &) {
                ++g_timeouts;
                g_fire_delay_us = std::chrono::duration_cast<std::chrono::microseconds>(qb::mono_now() - t0).count();
            }
            ctx.push<Done>();
        });
    }
};

/// The verdicts of the busy-core cases: what fires, when, and the measured premise that the core was busy.
void
expect_busy_core_fired_on_time(const char *label) {
    EXPECT_EQ(g_timeouts.load(), 1) << "a deadline on a core that is never idle must still fire (the busy-pass check)";
    EXPECT_EQ(g_idle_passes.load(), 0) << "a pass without a tick ran between the arm and the timeout: the chain was held back";
    EXPECT_TRUE(g_tick_after_timeout.load()) << "the tick chain stopped before the deadline fired: it did not fire on a busy core";
    std::printf("        [%s] %llu ticks during the wait, first one %lld us after t0, timeout fired %lld us after t0 (deadline %lld ms), "
                "%d busy passes ran past the deadline first\n",
                label, static_cast<unsigned long long>(g_wait_ticks.load()),
                static_cast<long long>(g_first_tick_ns.load() - g_arm_t0_ns.load()) / 1000, static_cast<long long>(g_fire_delay_us.load()),
                static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(kBusyWait).count()),
                g_ticks_after_deadline.load());
    EXPECT_GE(g_fire_delay_us.load(), std::chrono::duration_cast<std::chrono::microseconds>(kBusyWait).count()) << "never early";
    // The precise witness is the FIRE DELAY, read for the eye: tens to hundreds of microseconds past the deadline on a
    // quiet host. It is not bounded above: one wall-clock sample on a loaded host says how long the thread was off the
    // CPU, not how late the check was (Huly QB-1236). Lateness is asserted in PASSES: the deadline counted here is no
    // earlier than the true one, and once the pre-check's coarse reading reaches within a coarse tick of it, every pass
    // reads the precise clock, so the first pass past the deadline fires it before its tick runs -- at most one tick
    // lands past it, on any host and in any build. A pre-check that withheld the precise read until the coarse clock
    // itself crossed the deadline fires up to a coarse step late (a jiffy on Linux, 15.6 ms on Windows: tens to
    // hundreds of passes; Apple's approximate clock steps every few microseconds, where it cannot show), and a deadline
    // fired 5 ms late lands ~150 passes past it.
    EXPECT_LE(g_ticks_after_deadline.load(), 1) << "a busy pass ran past the deadline without the pre-check firing it";
}

void
run_busy_core(qb::duration stall_in_wait, qb::duration stall_at_arm) {
    reset();
    qb::Main main;
    unpin(main);
    auto mkt = main.addActor<SilentMarket>(0);
    main.addActor<BusyAsker>(0, mkt, stall_in_wait, stall_at_arm);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
}

TEST(AskDeadlines, ABusyCoreFiresOnTimeThroughTheCoarsePreCheck) {
    run_busy_core(qb::duration::zero(), qb::duration::zero());
    expect_busy_core_fired_on_time("busy");
}

// The same case with the core's thread off the CPU for the whole wait -- what a loaded host does to it, and what made the
// pass floor this case had fail (Huly QB-1236): a block right after the arm, past the deadline, leaves one pass in the wait.
TEST(AskDeadlines, ABusyCoreDescheduledForTheWholeWaitStillFiresThroughTheCoarsePreCheck) {
    run_busy_core(kBusyWait + 5ms, qb::duration::zero());
    expect_busy_core_fired_on_time("descheduled in the wait");
    EXPECT_GE(g_fire_delay_us.load(), std::chrono::duration_cast<std::chrono::microseconds>(kBusyWait + 5ms).count())
        << "the block lasted past the deadline: it cannot have fired before the core ran again";
}

// The thread off the CPU between the case's reading at the arm and the ask's own: the deadline the ask armed is later
// than `t0` plus the wait, and the passes the case counts past "the deadline" must be counted past the true one.
TEST(AskDeadlines, ABusyCoreDescheduledAtTheArmCountsPassesFromTheTrueDeadline) {
    run_busy_core(qb::duration::zero(), 25ms);
    expect_busy_core_fired_on_time("descheduled at the arm");
    EXPECT_GE(g_fire_delay_us.load(), std::chrono::duration_cast<std::chrono::microseconds>(kBusyWait + 25ms).count())
        << "the ask armed its deadline after the block";
}

// ---------------------------------------------------------------------------
// 5. Re-arming from a fired deadline: a timeout of one nanosecond fires on the NEXT pass, never
//    inside the check that is running, so a chain of immediate timeouts terminates pass by pass.
// ---------------------------------------------------------------------------
class ChainOfZeroTimeouts : public qb::Actor {
    qb::ActorId _market;

public:
    explicit ChainOfZeroTimeouts(qb::ActorId m)
        : _market(m) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ping>(*this);
        registerEvent<Done>(*this);
        auto mkt = _market;
        spawn([mkt](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            for (int i = 0; i < 5; ++i) {
                try {
                    co_await qb::ask(ctx, mkt, Ping{i}, 1ns);
                } catch (const qb::io::async::timeout_error &) {
                    ++g_timeouts;
                }
            }
            ctx.push<Done>();
        });
        co_return true;
    }
    void
    on(Ping &e) {
        resolve_ask(e);
    }
    void
    on(const Done &) {
        push<qb::KillEvent>(_market);
        kill();
    }
};

TEST(AskDeadlines, AOneNanosecondTimeoutFiresOnTheNextPassAndChains) {
    reset();
    qb::Main main;
    unpin(main);
    auto mkt = main.addActor<SilentMarket>(0);
    main.addActor<ChainOfZeroTimeouts>(0, mkt);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_EQ(g_timeouts.load(), 5);
}

// ---------------------------------------------------------------------------
// 6. A kill mid-wait: the scope cancel wins, and the dying frame disarms its deadline (the
//    list must not keep a node into freed memory -- the pass would fire into it).
// ---------------------------------------------------------------------------
class CancelledMidWait : public qb::Actor {
    qb::ActorId _market;

public:
    explicit CancelledMidWait(qb::ActorId m)
        : _market(m) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ping>(*this);
        registerEvent<Done>(*this);
        auto mkt = _market;
        spawn([mkt](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            try {
                co_await qb::ask(ctx, mkt, Ping{1}, 1s);
            } catch (const qb::io::async::cancelled_error &) {
                ++g_cancels;
            } catch (const qb::io::async::timeout_error &) {
                ++g_timeouts;
            }
        });
        push<Done>(id()); // handled on the next pass: kill while the ask still waits
        co_return true;
    }
    void
    on(Ping &e) {
        resolve_ask(e);
    }
    void
    on(const Done &) {
        push<qb::KillEvent>(_market);
        kill();
    }
};

/// Keeps the core alive a little after the asker died, so a deadline left in the list would get
/// its chance to fire into freed memory (ASan / a crash) before the core stops.
class Lingerer : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        spawn([](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            co_await ctx.sleep(60ms);
            if (qb::detail::deadlines_armed())
                g_armed_after = 1;
            else if (g_armed_after.load() < 0)
                g_armed_after = 0;
            ctx.push<qb::KillEvent>();
        });
        co_return true;
    }
};

TEST(AskDeadlines, AKillMidWaitCancelsAndDisarms) {
    reset();
    qb::Main main;
    unpin(main);
    auto mkt = main.addActor<SilentMarket>(0);
    main.addActor<CancelledMidWait>(0, mkt);
    main.addActor<Lingerer>(0);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_EQ(g_cancels.load(), 1) << "the scope cancel must win over a 1 s deadline";
    EXPECT_EQ(g_timeouts.load(), 0);
    EXPECT_EQ(g_armed_after.load(), 0) << "the dead asker's deadline must have left the list";
}

// ---------------------------------------------------------------------------
// 7. A PARKING core wakes for the deadline: the loop holds no timer for the request any more, so
//    the park's cap is the smaller of the core's latency and the time to the earliest deadline --
//    in both park shapes, the condition variable (no watcher) and the loop (a watcher active).
// ---------------------------------------------------------------------------
class ParkedAsker : public qb::Actor {
    qb::ActorId _market;
    bool        _with_watcher;

public:
    ParkedAsker(qb::ActorId m, bool with_watcher)
        : _market(m)
        , _with_watcher(with_watcher) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ping>(*this);
        registerEvent<Done>(*this);
        if (_with_watcher) // a libev timer the actor's kill cancels: the core parks INSIDE its loop (Park::Loop)
            spawn([](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> { co_await ctx.sleep(10s); });
        auto mkt = _market;
        spawn([mkt](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            const auto t0 = qb::mono_now();
            try {
                co_await qb::ask(ctx, mkt, Ping{1}, 30ms);
            } catch (const qb::io::async::timeout_error &) {
                ++g_timeouts;
                g_fire_delay_us = std::chrono::duration_cast<std::chrono::microseconds>(qb::mono_now() - t0).count();
            }
            ctx.push<Done>();
        });
        co_return true;
    }
    void
    on(Ping &e) {
        resolve_ask(e);
    }
    void
    on(const Done &) {
        push<qb::KillEvent>(_market);
        kill();
    }
};

constexpr std::int64_t kParkCutByTheDeadlineUs = 500'000;

static void
run_parked_once(bool with_watcher) {
    reset();
    qb::Main main;
    unpin(main);
    // Park on the first idle pass, for up to 3 s: a park the deadline does not bound would show
    // as ~1 s on the cv (one park's ceiling, QB-1227), 0.743 s in the loop (libev's).
    main.core(0).setLatency(3s).setIdleSpin(0us);
    auto mkt = main.addActor<SilentMarket>(0);
    main.addActor<ParkedAsker>(0, mkt, with_watcher);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_EQ(g_timeouts.load(), 1);
    std::printf("        [parked, %s] timeout fired %lld us after the arm (deadline 30 ms, latency 3 s)\n",
                with_watcher ? "loop park" : "cv park", static_cast<long long>(g_fire_delay_us.load()));
    EXPECT_GE(g_fire_delay_us.load(), 30'000) << "never early";
}

// The shortest of three runs at most, the first under the bound being the last: a thread the host stops is late once, a park
// the deadline does not bound is late every time.
static void
run_parked(bool with_watcher) {
    std::int64_t best = std::numeric_limits<std::int64_t>::max();
    for (int i = 0; i < 3 && best >= kParkCutByTheDeadlineUs; ++i) {
        run_parked_once(with_watcher);
        best = std::min<std::int64_t>(best, g_fire_delay_us.load());
    }
    EXPECT_LT(best, kParkCutByTheDeadlineUs)
        << "the park must be bounded by the deadline (~30 ms; 30.3 measured in isolation), not by the latency's 1 s park";
}

TEST(AskDeadlines, AParkingCoreWakesForTheDeadline_ConditionVariablePark) {
    run_parked(false);
}

TEST(AskDeadlines, AParkingCoreWakesForTheDeadline_LoopPark) {
    run_parked(true);
}

// ---------------------------------------------------------------------------
// 8. Many deadlines, of several timeouts (Huly QB-1284). Arming one, disarming one and firing the earliest read
//    O(log n) of the n deadlines pending at most -- O(1) for a deadline armed in order, the one-timeout case -- where
//    an arm once walked back over every later deadline of the core. A short timeout among long ones fires first, and
//    a fire that disarms or re-arms keeps today's outcome.
// ---------------------------------------------------------------------------
class ShortAmongLong : public qb::Actor {
    static constexpr int kLong = 64;
    qb::ActorId          _market;

public:
    explicit ShortAmongLong(qb::ActorId m)
        : _market(m) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ping>(*this);
        registerEvent<Done>(*this);
        auto mkt = _market;
        for (int i = 0; i < kLong; ++i) // pending until the kill: each a deadline 30 s away, the tail of the list
            spawn([mkt, i](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
                try {
                    co_await qb::ask(ctx, mkt, Ping{i}, 30s);
                } catch (const qb::io::async::timeout_error &) {
                    ++g_timeouts; // never: the kill ends them first
                } catch (const qb::io::async::cancelled_error &) {
                }
            });
        spawn([mkt](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            const auto t0 = qb::mono_now();
            try {
                co_await qb::ask(ctx, mkt, Ping{-1}, 30ms); // earlier than every pending one
            } catch (const qb::io::async::timeout_error &) {
                g_fire_delay_us = std::chrono::duration_cast<std::chrono::microseconds>(qb::mono_now() - t0).count();
                g_replies       = g_timeouts.load(); // the long ones that had fired by then: none
                ++g_timeouts;
            }
            g_armed_after = qb::detail::deadlines_armed() ? 1 : 0; // the long ones stay armed
            ctx.push<Done>();
        });
        co_return true;
    }
    void
    on(Ping &e) {
        resolve_ask(e);
    }
    void
    on(const Done &) {
        push<qb::KillEvent>(_market);
        kill();
    }
};

TEST(AskDeadlines, AShortTimeoutAmongLongOnesPendingFiresFirstAndAlone) {
    reset();
    qb::Main main;
    unpin(main);
    auto mkt = main.addActor<SilentMarket>(0);
    main.addActor<ShortAmongLong>(0, mkt);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_EQ(g_timeouts.load(), 1) << "only the short ask may time out";
    EXPECT_EQ(g_replies.load(), 0) << "no long ask fired before the short one";
    EXPECT_EQ(g_armed_after.load(), 1) << "the long asks' deadlines stay armed after the short one fired";
    EXPECT_GE(g_fire_delay_us.load(), 30'000) << "never early";
    EXPECT_LT(g_fire_delay_us.load(), 20'000'000) << "well before the long ones' 30 s";
}

// Deadlines armed from an onInit(), all in one pass: `late` (a minute) is the list's tail, so `first`, `doomed` and `last`
// (a timeout of zero each, one nanosecond past their arm) go into the tree, in that order. The check that finds them due
// fires `first`, whose callback disarms `doomed` -- due, and next -- and re-arms itself, twice in all; `last` fires in
// the same check, `doomed` never; each re-arm of `first` fires on a later pass, never in the check that re-armed it. The
// last fire of `first` re-arms `late` at zero, still armed: it fires last, on a later pass, and ends the run.
struct FireLog {
    std::vector<std::pair<int, std::uint64_t>> fired; ///< (tag, the core's pass) for each fire, in order
};

class FiresUnderTheCheck : public qb::Actor {
    struct Pending {
        qb::detail::request_deadline deadline;
        FiresUnderTheCheck          *owner = nullptr;
        int                          tag   = 0;
    };
    std::array<Pending, 4> _p{}; // first, doomed, last, late
    int                    _rearms = 0;

    static void
    fired(void *arg) noexcept {
        auto &p    = *static_cast<Pending *>(arg);
        auto &self = *p.owner;
        g_log.fired.emplace_back(p.tag, self.getCoreStats().loop_passes);
        if (p.tag == 0) {
            qb::detail::deadline_disarm(self._p[1].deadline); // the next due one, in the tree, left before it fires
            if (self._rearms++ < 2)
                qb::detail::deadline_arm(p.deadline, qb::duration::zero(), &fired, &p); // fires on a later pass
            else
                qb::detail::deadline_arm(self._p[3].deadline, qb::duration::zero(), &fired, &self._p[3]);
        }
        if (p.tag == 3)
            self.push<Done>(self.id());
    }

public:
    static inline FireLog g_log;

    ~FiresUnderTheCheck() override {
        for (auto &p : _p)
            qb::detail::deadline_disarm(p.deadline);
    }
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Done>(*this);
        for (int i = 0; i < 4; ++i) {
            _p[static_cast<std::size_t>(i)].owner = this;
            _p[static_cast<std::size_t>(i)].tag   = i;
        }
        qb::detail::deadline_arm(_p[3].deadline, 60s, &fired, &_p[3]);
        for (int i = 0; i < 3; ++i)
            qb::detail::deadline_arm(_p[static_cast<std::size_t>(i)].deadline, qb::duration::zero(), &fired, &_p[static_cast<std::size_t>(i)]);
        co_return true;
    }
    void
    on(const Done &) {
        kill();
    }
};

TEST(AskDeadlines, AFireThatDisarmsTheNextDueOrReArmsItselfKeepsTheCheckToWhatWasDue) {
    reset();
    FiresUnderTheCheck::g_log = {};
    qb::Main main;
    unpin(main);
    main.addActor<FiresUnderTheCheck>(0);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    const auto      &fired = FiresUnderTheCheck::g_log.fired;
    std::vector<int> tags;
    for (auto const &[tag, pass] : fired)
        tags.push_back(tag);
    EXPECT_EQ(tags, (std::vector<int>{0, 2, 0, 0, 3})) << "first, then last in the same check; first twice more; late; doomed never";
    ASSERT_EQ(fired.size(), 5u);
    EXPECT_EQ(fired[0].second, fired[1].second) << "first and last are due in one check";
    EXPECT_LT(fired[1].second, fired[2].second) << "a re-arm from a fire fires on a later pass";
    EXPECT_LT(fired[2].second, fired[3].second) << "a re-arm from a fire fires on a later pass";
}

// A deadline re-armed while it is still armed is unlinked first, then linked once. Armed at 60 s, another at 120 s, the
// first re-armed at 180 s -- past the other --, then both disarmed: nothing is left armed. Armed at 5 ms, another at
// 1 s, the first re-armed at 40 ms: it fires once, at 40 ms or later. Without the unlink a re-arm links the node a
// second time while its first links stand: the disarms leave it in the list.
struct ReArmed {
    int                                   fires = 0;
    std::chrono::steady_clock::time_point armed_at;
    std::int64_t                          fired_after_us     = -1;
    int                                   armed_after_disarm = -1;
};

class ReArmsAnArmedDeadline : public qb::Actor {
    qb::detail::request_deadline _deadline;
    qb::detail::request_deadline _other;

    static void
    fired(void *arg) noexcept {
        auto &self = *static_cast<ReArmsAnArmedDeadline *>(arg);
        ++g_rearmed.fires;
        g_rearmed.fired_after_us =
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - g_rearmed.armed_at).count();
        qb::detail::deadline_disarm(self._other);
        self.push<Done>(self.id());
    }

public:
    static inline ReArmed g_rearmed;

    ~ReArmsAnArmedDeadline() override {
        qb::detail::deadline_disarm(_deadline);
        qb::detail::deadline_disarm(_other);
    }
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Done>(*this);
        qb::detail::deadline_arm(_deadline, 60s, &fired, this);
        qb::detail::deadline_arm(_other, 120s, &fired, this);
        qb::detail::deadline_arm(_deadline, 180s, &fired, this); // re-armed while armed, past the other
        qb::detail::deadline_disarm(_deadline);
        qb::detail::deadline_disarm(_other);
        g_rearmed.armed_after_disarm = qb::detail::deadlines_armed() ? 1 : 0;
        if (g_rearmed.armed_after_disarm != 0) { // the list holds a node it no longer should: end before any fire
            push<Done>(id());
            co_return true;
        }
        g_rearmed.armed_at = std::chrono::steady_clock::now();
        qb::detail::deadline_arm(_deadline, 5ms, &fired, this);
        qb::detail::deadline_arm(_other, 1s, &fired, this);
        qb::detail::deadline_arm(_deadline, 40ms, &fired, this); // re-armed before it fires
        co_return true;
    }
    void
    on(const Done &) {
        kill();
    }
};

TEST(AskDeadlines, ADeadlineReArmedWhileArmedIsLinkedOnceAndFiresOnceAtTheLaterInstant) {
    reset();
    ReArmsAnArmedDeadline::g_rearmed = {};
    qb::Main main;
    unpin(main);
    main.addActor<ReArmsAnArmedDeadline>(0);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    auto const &r = ReArmsAnArmedDeadline::g_rearmed;
    EXPECT_EQ(r.armed_after_disarm, 0) << "a re-armed then disarmed deadline left a node armed";
    EXPECT_EQ(r.fires, r.armed_after_disarm == 0 ? 1 : 0) << "fired once";
    if (r.armed_after_disarm == 0) {
        EXPECT_GE(r.fired_after_us, 40'000) << "fired at the later instant, not at the first one";
    }
}

} // namespace ask_deadlines_test

// The steps themselves, on nodes and lists of the test's own whose every read of a link and of an `at` is counted
// (`qb::detail::deadline_order` is a template for this; the core instantiates it with `request_deadline` and
// `deadline_list`). No clock is read.
namespace deadline_order_test {

struct Reads {
    std::uint64_t links = 0; ///< links followed: the nodes a step stepped onto
    std::uint64_t keys  = 0; ///< `at` compared
    [[nodiscard]] std::uint64_t
    total() const noexcept {
        return links + keys;
    }
};
Reads g_reads;

/// A link whose reads are counted; a write reads no node.
template <typename T>
class Link {
    T *_p = nullptr;

public:
    Link() = default;
    Link(T *p) noexcept // NOLINT: a link is set from a node pointer, as `request_deadline`'s are
        : _p(p) {}
    Link &
    operator=(T *p) noexcept {
        _p = p;
        return *this;
    }
    operator T *() const noexcept { // NOLINT: read as a node pointer, as `request_deadline`'s are
        ++g_reads.links;
        return _p;
    }
    T *
    operator->() const noexcept {
        ++g_reads.links;
        return _p;
    }
    [[nodiscard]] T *
    raw() const noexcept { // the checks' own reads, not counted
        return _p;
    }
};

/// An `at` whose comparisons are counted.
struct Key {
    std::uint64_t v = 0;
    friend bool
    operator<(Key const a, Key const b) noexcept {
        ++g_reads.keys;
        return a.v < b.v;
    }
    friend bool
    operator>(Key const a, Key const b) noexcept {
        ++g_reads.keys;
        return a.v > b.v;
    }
    friend bool
    operator==(Key const a, Key const b) noexcept {
        ++g_reads.keys;
        return a.v == b.v;
    }
};

struct Node {
    Node         *operator&() = delete;
    Key           at;
    std::uint64_t seq = 0;
    Link<Node>    prev;
    Link<Node>    next;
    Link<Node>    up;
    std::uint8_t  place = 0;
    bool          armed = false; // the test's own bookkeeping
};

struct List {
    Link<Node>    first;
    Link<Node>    head;
    Link<Node>    tail;
    Link<Node>    root;
    std::uint64_t seq = 0;
};

using order = qb::detail::deadline_order<List, Node>;

/// What one step read.
template <typename Step>
std::uint64_t
counted(Step &&step) {
    g_reads = {};
    step();
    return g_reads.total();
}

std::uint64_t
arm(List &l, Node &d, std::uint64_t const at) {
    if (d.armed)
        order::remove(l, d);
    d.at    = Key{at};
    d.armed = true;
    return counted([&] { order::insert(l, d); });
}

std::uint64_t
disarm(List &l, Node &d) {
    d.armed = false;
    return counted([&] { order::remove(l, d); });
}

/// The pass's loop: the earliest node, removed, as `deadlines_check` fires it.
std::uint64_t
fire_first(List &l, Node *&fired) {
    return counted([&] {
        fired        = l.first;
        fired->armed = false;
        order::remove(l, *fired);
    });
}

/// The most a step may read with n deadlines armed: a constant number of reads per level of the tree, whose height is
/// at most 2 log2(n + 1), and a constant.
std::uint64_t
log_bound(std::uint64_t const n) {
    const auto levels = 2 * static_cast<std::uint64_t>(std::bit_width(n + 1));
    return 8 * levels + 16;
}

constexpr std::uint64_t kInOrder = 12; ///< the most an arm in order, or the removal of the list's head, may read

struct Most {
    std::uint64_t most = 0;
    std::uint64_t all  = 0;
    void
    add(std::uint64_t const r) {
        most = std::max(most, r);
        all += r;
    }
};

void
print(char const *what, std::uint64_t const n, Most const &m, std::uint64_t const steps) {
    std::printf("        [%s, n=%llu] %llu steps read %llu in all, at most %llu in one\n", what, static_cast<unsigned long long>(n),
                static_cast<unsigned long long>(steps), static_cast<unsigned long long>(m.all), static_cast<unsigned long long>(m.most));
}

// One timeout for every request, armed in order: each arm and each removal of the earliest reads a constant, at 1 000
// and at 16 000 deadlines pending -- what the list read too.
TEST(DeadlineOrder, ArmedInOrderAnArmAndTheEarliestsRemovalReadAConstant) {
    for (const std::uint64_t n : {std::uint64_t{1000}, std::uint64_t{16000}}) {
        std::vector<Node> nodes(n);
        List              l;
        Most              arms;
        Most              fires;
        for (std::uint64_t i = 0; i < n; ++i)
            arms.add(arm(l, nodes[i], 30'000'000'000ull + i / 4)); // four arms share each instant
        for (std::uint64_t i = 0; i < n; ++i) {
            Node *fired = nullptr;
            fires.add(fire_first(l, fired));
            ASSERT_EQ(fired, std::addressof(nodes[i])) << "fired out of arming order";
        }
        print("armed in order", n, arms, n);
        print("the earliest removed", n, fires, n);
        EXPECT_LE(arms.most, kInOrder) << n;
        EXPECT_LE(fires.most, kInOrder) << n;
    }
}

// Two timeouts: n requests pending at 30 s, then n armed at 1 s -- each short one earlier than every long one. Then
// the deadline `ask_by` propagates: n requests' first stages at one budget each, then their second stages, armed at
// the same instants, each earlier than the later requests' first stages. Every arm, every removal in a seeded order and
// every fire reads O(log n), at 1 000 and at 16 000 per side -- where an arm walked back over every later deadline
// (16 000 for each short arm, 256 000 000 for the burst).
TEST(DeadlineOrder, AnArmADisarmAndAFireReadLogNWhateverTheTimeouts) {
    for (const std::uint64_t n : {std::uint64_t{1000}, std::uint64_t{16000}}) {
        const std::uint64_t bound = log_bound(2 * n);
        {
            std::vector<Node> nodes(2 * n);
            List              l;
            Most              longs;
            Most              shorts;
            Most              disarms;
            for (std::uint64_t i = 0; i < n; ++i)
                longs.add(arm(l, nodes[i], 30'000'000'000ull + i));
            for (std::uint64_t i = 0; i < n; ++i)
                shorts.add(arm(l, nodes[n + i], 1'000'000'000ull + i));
            std::uint64_t            seed = 0x2545f4914f6cdd1dull;
            std::vector<std::size_t> order_of(2 * n);
            for (std::size_t i = 0; i < order_of.size(); ++i)
                order_of[i] = i;
            for (std::size_t i = order_of.size() - 1; i > 0; --i) {
                seed ^= seed << 13;
                seed ^= seed >> 7;
                seed ^= seed << 17;
                std::swap(order_of[i], order_of[seed % (i + 1)]);
            }
            for (const std::size_t i : order_of)
                disarms.add(disarm(l, nodes[i]));
            EXPECT_EQ(l.first.raw(), nullptr);
            EXPECT_EQ(l.head.raw(), nullptr);
            EXPECT_EQ(l.root.raw(), nullptr);
            print("30 s pending, armed in order", n, longs, n);
            print("1 s armed after them", n, shorts, n);
            print("all disarmed, seeded order", 2 * n, disarms, 2 * n);
            EXPECT_LE(longs.most, kInOrder) << n;
            EXPECT_LE(shorts.most, bound) << n << " long deadlines pending: a short arm read more than log n";
            EXPECT_LE(disarms.most, bound) << n;
        }
        {
            std::vector<Node> first_stage(2 * n);
            std::vector<Node> second_stage(n);
            List              l;
            Most              seconds;
            Most              fires;
            for (std::uint64_t r = 0; r < 2 * n; ++r)
                arm(l, first_stage[r], 5'000'000'000ull + 1000 * r);
            for (std::uint64_t r = 0; r < n; ++r) // request r's second stage: its budget's instant, propagated
                seconds.add(arm(l, second_stage[r], 5'000'000'000ull + 1000 * r));
            for (std::uint64_t k = 0; k < 3 * n; ++k) {
                Node *fired = nullptr;
                fires.add(fire_first(l, fired));
            }
            EXPECT_EQ(l.first.raw(), nullptr);
            print("ask_by second stages", n, seconds, n);
            print("fired in order", 3 * n, fires, 3 * n);
            EXPECT_LE(seconds.most, bound) << n << " requests in flight: a propagated deadline read more than log n";
            EXPECT_LE(fires.most, bound) << n;
        }
    }
}

// The order, against a model: a seeded run of arms (few instants, so that many fall on one), re-arms, disarms and
// fires of the earliest, over 512 nodes. After each step the earliest is the model's -- the least `at`, then the
// earliest arm -- and the tree is a red-black tree: a black root, no red node under a red one, one count of black
// nodes on every path, each node its children's parent, in order; the list in order; every armed node in one of them.
struct Shape {
    std::size_t count = 0;
    bool        ok    = true;
};

int
black_height(Node const *n, Node const *parent, Node const *&previous, Shape &shape) {
    if (n == nullptr)
        return 1;
    shape.ok =
        shape.ok && n->up.raw() == parent && (n->place == qb::detail::deadline_place::red || n->place == qb::detail::deadline_place::black);
    if (n->place == qb::detail::deadline_place::red)
        shape.ok = shape.ok && (parent == nullptr || parent->place != qb::detail::deadline_place::red);
    const int left = black_height(n->prev.raw(), n, previous, shape);
    if (previous != nullptr)
        shape.ok = shape.ok && (previous->at.v < n->at.v || (previous->at.v == n->at.v && previous->seq < n->seq));
    previous = n;
    ++shape.count;
    const int right = black_height(n->next.raw(), n, previous, shape);
    shape.ok        = shape.ok && left == right;
    return left + (n->place == qb::detail::deadline_place::black ? 1 : 0);
}

TEST(DeadlineOrder, TheEarliestIsTheModelsAndTheTreeStaysRedBlack) {
    constexpr std::size_t                             kNodes = 512;
    std::vector<Node>                                 nodes(kNodes);
    List                                              l;
    std::set<std::pair<std::uint64_t, std::uint64_t>> model; // (at, seq) of every armed node
    std::uint64_t                                     seed  = 0x9e3779b97f4a7c15ull;
    std::uint64_t                                     clock = 1000;
    std::size_t                                       ties  = 0; // fires that chose between two nodes of one instant
    for (int step = 0; step < 200'000; ++step) {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        Node     &d    = nodes[seed % kNodes];
        const int what = static_cast<int>((seed >> 32) % 8);
        if (what < 4) { // arm or re-arm: now plus one of four timeouts, the clock moving slowly
            clock += (seed >> 40) % 3;
            if (d.armed)
                model.erase({d.at.v, d.seq});
            arm(l, d, clock + std::array<std::uint64_t, 4>{1, 50, 50, 400}[static_cast<std::size_t>((seed >> 20) % 4)]);
            model.insert({d.at.v, d.seq});
        } else if (what < 6) {
            if (d.armed) {
                model.erase({d.at.v, d.seq});
                disarm(l, d);
            }
        } else if (!model.empty()) {
            Node *fired = nullptr;
            fire_first(l, fired);
            ASSERT_EQ(std::make_pair(fired->at.v, fired->seq), *model.begin()) << "step " << step << ": not the earliest";
            if (std::next(model.begin()) != model.end() && std::next(model.begin())->first == fired->at.v)
                ++ties;
            model.erase(model.begin());
        }
        ASSERT_EQ(l.first.raw() == nullptr, model.empty()) << "step " << step;
        if (!model.empty()) {
            ASSERT_EQ(std::make_pair(l.first.raw()->at.v, l.first.raw()->seq), *model.begin()) << "step " << step;
        }
        if (step % 64 == 0 || step > 199'000) {
            Shape       shape;
            Node const *previous = nullptr;
            const Node *root     = l.root.raw();
            black_height(root, nullptr, previous, shape);
            ASSERT_TRUE(shape.ok) << "step " << step << ": not a red-black tree in order";
            ASSERT_TRUE(root == nullptr || root->place == qb::detail::deadline_place::black) << "step " << step;
            std::size_t listed = 0;
            for (Node const *n = l.head.raw(); n != nullptr; n = n->next.raw()) {
                ASSERT_EQ(n->place, qb::detail::deadline_place::list) << "step " << step;
                Node const *const after = n->next.raw();
                ASSERT_TRUE(after == nullptr || n->at.v < after->at.v || (n->at.v == after->at.v && n->seq < after->seq))
                    << "step " << step << ": the list out of order";
                ASSERT_TRUE(after == nullptr ? l.tail.raw() == n : after->prev.raw() == n) << "step " << step << ": a back link";
                ++listed;
            }
            ASSERT_EQ(listed + shape.count, model.size()) << "step " << step << ": an armed node in neither";
        }
    }
    std::printf("        [model] 200000 steps, %zu fires chose between two deadlines of one instant\n", ties);
    EXPECT_GT(ties, 100u) << "the run must fire deadlines of one instant: the order between them is what it checks";
}

// One or a few longer requests armed first, then requests that share one shorter timeout, armed in order, four at each
// instant: each of those falls before the longer ones, and after the earlier arms of its instant. With 3 or 4 longer deadlines -- at most
// `step_back` (4) of the list's after it -- each arm steps back over them into the list: it reads the same at 16 as at 16 000 deadlines
// pending. With 5, each goes into the tree: O(log n). Where an arm read 2 or 3 nodes from the tail before 3.4, the tree read up to 213 at 16
// 000 behind a single longer deadline.
TEST(DeadlineOrder, AnArmWithFourOfTheListsDeadlinesAfterItReadsTheSameAt16AsAt16000) {
    static_assert(order::step_back == 4);
    for (const std::uint64_t longer : {std::uint64_t{1}, std::uint64_t{3}, std::uint64_t{4}, std::uint64_t{5}}) {
        std::uint64_t most_at[2] = {0, 0};
        for (std::size_t i = 0; i < 2; ++i) {
            const std::uint64_t n = i == 0 ? 16 : 16000;
            std::vector<Node>   nodes(longer + n);
            List                l;
            for (std::uint64_t k = 0; k < longer; ++k)
                arm(l, nodes[k], 30'000'000'000ull + k); // the longer requests: a health check, a ping
            Most arms;
            for (std::uint64_t k = 0; k < n; ++k)
                arms.add(arm(l, nodes[longer + k], 1'000'000'000ull + k / 4)); // one shorter timeout, four arms an instant
            most_at[i]           = arms.most;
            std::uint64_t listed = 0; // the step back's boundary, by place
            for (std::uint64_t k = 0; k < n; ++k)
                listed += nodes[longer + k].place == qb::detail::deadline_place::list ? 1 : 0;
            EXPECT_EQ(listed, longer <= order::step_back ? n : 0u) << longer << " longer, n=" << n << ": arms into the list";
            print(longer == 1   ? "after 1 longer"
                  : longer == 3 ? "after 3 longer"
                  : longer == 4 ? "after 4 longer"
                                : "after 5 longer",
                  n, arms, n);
            for (std::uint64_t k = 0; k < longer + n; ++k) { // they fire in order: the short ones, then the longer
                Node *fired = nullptr;
                fire_first(l, fired);
                ASSERT_EQ(fired, std::addressof(nodes[k < n ? longer + k : k - n])) << longer << " longer, n=" << n << ": fired out of order";
            }
        }
        if (longer <= order::step_back) {
            EXPECT_EQ(most_at[1], most_at[0]) << longer << " longer: an arm read more at 16 000 pending than at 16";
            EXPECT_LE(most_at[1], kInOrder + 2 * longer) << longer << " longer";
        } else {
            EXPECT_LE(most_at[1], log_bound(longer + 16000)) << longer << " longer";
        }
    }
}

} // namespace deadline_order_test

// ---------------------------------------------------------------------------------------------------------------------
// A deadline outlives its core (Huly QB-1284). A program may hold the task of a wait itself: it then outlives the actor
// and the engine it waited in, armed, and dies when the program drops it -- between two engines, or while another runs
// on the same thread. A core that ends takes every deadline out of its order, so that none names another's memory: a
// frame that dies later reads and writes its own node alone.
// ---------------------------------------------------------------------------------------------------------------------
namespace deadline_after_core_test {

enum class Wait { ready_async, ask };

struct Run {
    Wait                                     wait;
    std::size_t                              waits; ///< one, or two linked to each other
    std::array<qb::io::async::task<void>, 2> held{};
    int                                      armed_as_first_ended = -1;
    int                                      armed_before = -1, armed_after = -1; ///< in the second core, around the old wait's death
    bool                                     timed_out = false;
    std::chrono::steady_clock::time_point    since{};
};
Run *g_run = nullptr;

struct Question : qb::Request<int> {};

class Starting final : public qb::Actor { // its onInit() ends when it is killed
public:
    qb::io::async::task<bool>
    onInit() override {
        co_await context().until_cancelled();
        co_return true;
    }
};

class Silent final : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Question>(*this);
        co_return true;
    }
    void
    on(Question const &) {}
};

qb::io::async::task<void>
wait_ready(qb::ActorHandle<Starting> const target, qb::ScopedCoroContext const ctx) {
    (void) co_await target.ready_async(ctx, 600s);
}

qb::io::async::task<void>
wait_answer(qb::ActorId const target, qb::ScopedCoroContext const ctx) {
    (void) co_await qb::ask(ctx, target, Question{}, 600s);
}

/// Begins the waits, keeps their frames in the run, and ends its engine, as a handler that throws does.
class First final
    : public qb::Actor
    , public qb::ICallback {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) override {
        unregisterCallback();
        const qb::ScopedCoroContext ctx(this, qb::io::async::cancellation_token{}); // of the program: no actor's end cancels it
        for (std::size_t i = 0; i < g_run->waits; ++i) {
            g_run->held[i] =
                g_run->wait == Wait::ready_async ? wait_ready(addRefActor<Starting>(), ctx) : wait_answer(addRefActor<Silent>().id(), ctx);
            g_run->held[i].handle().resume(); // to its wait
        }
        g_run->armed_as_first_ended = qb::detail::deadlines_armed() ? 1 : 0;
        throw std::runtime_error("the core ends here, the waits armed"); // no pass after this one answers them
    }
};

/// Drops an old wait while a deadline of its own is armed, which then ends its `ask`.
class Second final
    : public qb::Actor
    , public qb::ICallback {
    int _ticks = 0;

public:
    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) override {
        if (++_ticks == 1) {
            spawn([target = addRefActor<Silent>().id()](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
                try {
                    (void) co_await qb::ask(ctx, target, Question{}, 20ms);
                } catch (qb::io::async::timeout_error const &) {
                    g_run->timed_out = true;
                }
            });
            g_run->since = std::chrono::steady_clock::now();
        } else if (g_run->armed_before != 1) {
            g_run->armed_before = qb::detail::deadlines_armed() ? 1 : 0;
            if (g_run->armed_before != 1 && !g_run->timed_out)
                return; // its ask has not begun
            g_run->held[g_run->waits - 1] = {};
            g_run->armed_after            = qb::detail::deadlines_armed() ? 1 : 0;
        } else if (g_run->timed_out || std::chrono::steady_clock::now() - g_run->since > 60s) { // the second: a deadline lost
            qb::Main::stop();
        }
    }
};

void
outlive_their_core(Wait const wait, std::size_t const waits) {
    Run run{.wait = wait, .waits = waits};
    g_run = &run;
    {
        qb::Main main;
        main.addActor<First>(0);
        main.start(false);
        main.join();
        EXPECT_TRUE(main.hasError());
    }
    EXPECT_EQ(run.armed_as_first_ended, 1) << "the case must end the first engine with the waits armed";
    if (waits == 2)
        run.held[0] = {}; // between the two engines
    {
        qb::Main main;
        main.addActor<Second>(0);
        main.start(false); // on the same thread
        main.join();
    }
    EXPECT_EQ(run.armed_before, 1);
    EXPECT_EQ(run.armed_after, 1) << "a wait of an ended core took the running core's deadline with it";
    EXPECT_TRUE(run.timed_out) << "the second engine's ask never timed out";
    g_run = nullptr;
}

TEST(DeadlineAfterItsCore, AHeldReadyAsyncDropsUnderAnotherEngine) {
    outlive_their_core(Wait::ready_async, 1);
}

TEST(DeadlineAfterItsCore, TwoHeldReadyAsyncDropBetweenTwoEnginesAndUnderAnother) {
    outlive_their_core(Wait::ready_async, 2);
}

TEST(DeadlineAfterItsCore, AHeldAskDropsUnderAnotherEngine) {
    outlive_their_core(Wait::ask, 1);
}

TEST(DeadlineAfterItsCore, TwoHeldAsksDropBetweenTwoEnginesAndUnderAnother) {
    outlive_their_core(Wait::ask, 2);
}

// The nodes themselves, of the list and of the tree, in memory the case keeps: the core's end unlinks each, fires none.
TEST(DeadlineAfterItsCore, TheEndOfACoreUnlinksEveryDeadlineAndFiresNone) {
    static std::array<qb::detail::request_deadline, 40> nodes;
    static int                                          fired = 0;
    nodes.fill({});
    fired = 0;
    class Arms final : public qb::Actor {
    public:
        qb::io::async::task<bool>
        onInit() override {
            for (std::size_t i = 0; i < nodes.size(); ++i) // later and later, then earlier and earlier
                qb::detail::deadline_arm(nodes[i], 600s + (i < 10 ? 1s * i : -1s * i), [](void *) noexcept { ++fired; }, nullptr);
            qb::Main::stop();
            co_return true;
        }
    };
    qb::Main main;
    main.addActor<Arms>(0);
    main.start(false);
    main.join();
    int linked = 0;
    for (auto const &node : nodes)
        linked += node.armed() ? 1 : 0;
    EXPECT_EQ(linked, 0) << "deadlines still armed once their core is gone: the end of each would write to the others";
    EXPECT_EQ(fired, 0);
}

} // namespace deadline_after_core_test
