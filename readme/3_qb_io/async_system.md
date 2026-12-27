# The async runtime: the event loop and its turn

> **Audience:** Adopter · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported) — 90fa721f

`qb::io::async` is one libev-backed event loop per thread. Almost every rule in `qb-io` — why `defer` runs next turn, why `co_await` gives the thread back, why `callback(f)` is not deferred at all, why the coroutine drain is capped — is a consequence of the order in which one turn of that loop does its work. This page owns that order.

**Prerequisites:** [qb-io overview](./README.md) · [The time vocabulary](../0_foundations/time.md) — **See also:** [C++20 coroutines](./coroutines.md) · [Transports](./transports.md) · [Protocols](./protocols.md) · [What has no coroutine form](./gaps.md) · [Async, lifecycle, and allocation invariants](../7_reference/io_invariants.md)

## One loop, one thread, no lock

`qb::io::async::listener` is the class that holds every watcher registered on this thread; its one data member of interest is the libev loop it owns, `_loop` (`src/qb/io/async/listener.h:458`). You never construct one and you never pass one around: it is a `thread_local` static member named `current` (`src/qb/io/async/listener.h:288`), and its loop is built on the first use that needs one -- an event registered, a coroutine that sleeps, `loop()` -- so a thread that uses nothing of qb builds no loop (3.4, Huly QB-1246).

That single design choice is where qb-io's thread safety comes from. There is no mutex, no atomic and no work-stealing anywhere in the reactor. A `listener` and every object registered with it belong to exactly one thread, and objects reach each other only because they are on the same thread. Under `qb-core` a `VirtualCore` *is* a thread, therefore it is a listener, therefore everything on this page is per-core.

The one set of threads qb-io starts itself is the offload pool (3.3), and it is confined by construction: [`co_await offload(fn, args...)`](./coroutines.md#offloading-blocking-work) runs a call there and hands the result back to the loop that awaited it, through that thread's own `ev_async` — the pool never touches a loop, a watcher or anything registered on one. No pool thread exists before the first `offload` of the process.

Three consequences follow immediately, and all three are load-bearing:

- **An I/O object may not be shared across threads.** Not "should not" — the watcher it registered lives in another thread's loop, and stopping or restarting it from here corrupts libev's per-fd bookkeeping. On Windows the epoll backend is wepoll (IOCP), which additionally requires the whole loop lifecycle to stay on one thread (`src/qb/io/async/listener.h:250-252`).
- **`listener::current` is one per thread, not one per thread per binary image.** Its definition is `inline` **in the header** and `QB_ABI_ANCHOR`-annotated, because an out-of-line `thread_local` emits a `non-external` TLS descriptor: a host executable and a `dlopen`ed plugin that each statically link `libqb-io.a` would then hold *two* event loops for one thread, and everything the second registers goes into a loop nobody runs — silently (`src/qb/io/async/listener.h:2414`). The definition site carries the measurement. Do not move it into a `.cpp`.
- **The libev backend is auto-selected, and overridable for measurement only.** The loop is built with `_resolve_backend_flags()` (`src/qb/io/async/listener.h:1189`) -- in the constructor of a listener of one's own, at the first use that needs a loop for the thread's -- which reads `QB_EV_BACKEND` and accepts `select`, `poll`, `epoll`, `kqueue`, `port`, `linuxaio`, `iouring`/`io_uring` and `auto`. The selection is safe by construction: an unknown name, a backend not compiled in, and a backend that fails to initialise at runtime (io_uring under a restrictive seccomp profile, for instance) all degrade to `EVFLAG_AUTO` with a one-line stderr notice, never a throw — the last case is caught by creating and destroying a throwaway probe loop first (`src/qb/io/async/listener.h:1233-1236`). Ask the running loop what it chose with `backend()` and `backend_name(unsigned)` (`src/qb/io/async/listener.h:1375`, `:1387`).

`qb::io::async::init()` exists for symmetry and is a **no-op** — its whole body is a comment (`src/qb/io/async/listener.h:2455`). It deliberately does *not* clear anything: fixtures that share a thread's listener would have their already-registered watchers invalidated, leaving dangling `_async_event` references in live objects. When you genuinely want a clean loop — a test `TearDown`, a restart — call `listener::current.clear()` (`src/qb/io/async/listener.h:1426`).

## The turn

`listener::run(flag)` is one turn. It does four things, in this order, every time:

```mermaid
flowchart TD
    A["run(flag) — a fresh per-turn count"] --> B["_loop.run(flag)<br/>libev: poll the backend, collect pendings"]
    B --> C["invoke pendings, highest priority first<br/>each calls IRegisteredKernelEvent::invoke()<br/>which calls your on(event) handler"]
    C --> D["blocking run only: _defer_wake fires LAST — EV_MINPRI<br/>so the in-loop defer drain lands after every watcher"]
    D --> E["_loop.run returns"]
    E --> F["_drain_deferred() — every defer queued before this pass<br/>a non-blocking turn's one drain"]
    F --> G["_coro_scheduler->run_ready(65536)<br/>resume ready coroutines, capped per turn<br/>returns 0 when the pass is nested in a drain"]
    G --> H["return to the caller"]
```
<!-- src: qb/src/qb/io/async/listener.h:1764-1842 -->

Read it as a rule set:

1. **Watchers run first, and they run inside libev.** libev polls the backend, builds a pending list, and invokes it. Each pending watcher's callback is `listener::on(EV_EVENT&, int)` (`src/qb/io/async/listener.h:1611`), which stamps `_revents` onto the wrapper and calls `IRegisteredKernelEvent::invoke()` — which is what finally calls *your* `on(event::io const&)`, `on(event::timer&)` or `on(event::file const&)`.
2. **Deferred callbacks run at the tail of the turn, one generation per call.** A non-blocking turn drains them in one place, `_drain_deferred()` after the loop returns (`src/qb/io/async/listener.h:1808`), after every watcher the call invoked — those libev runs on *entry* to `ev_run` (a watcher fed between two passes, as `disconnect()` feeds one) and those of its iteration alike. A blocking run (`run(0)`, `EVRUN_ONCE`) may not return to that drain while a watcher is active, so it is also serviced from inside the loop: `_defer_wake` is a never-started `ev::timer` parked at `EV_MINPRI` (`src/qb/io/async/listener.h:776`, `:1259`), which `defer()` *feeds* under a blocking run (`src/qb/io/async/listener.h:1904-1905`) and to which the run hands what was queued before it, on entry (`src/qb/io/async/listener.h:831-832`). One caller does not feed it — a callback that hook is draining, whose own `defer()` the hook's re-arm serves ([below](#a-defer-that-defers)). Because libev drains pendings highest-priority-first and every qb watcher stays at the default priority, that hook runs after every other watcher pending in the same iteration, and a non-blocking turn that finds it fired stands it down (`src/qb/io/async/listener.h:831-832`). Until 3.3 the hook was fed under every run: a non-blocking call whose loop invoked a fed watcher on entry drained there, and the hook's re-arm fired in the same call's iteration — two generations of deferred callbacks in one `run(EVRUN_NOWAIT)` (Huly QB-448).
3. **Ready coroutines run last, and the drain is bounded** — unless the pass is nested in a drain, which resumes them itself.

> Each `run()` call finishes its turn in a fixed order: libev watchers first, then the **deferred queue** (`defer()` callbacks — drained before coroutines, so a `defer()` that wakes a coroutine is picked up in the same turn), then ready coroutines through the listener's scheduler. The coroutine drain is **bounded** at `listener::kMaxCoroutineResumesPerTurn` (65536) per turn, deliberately: two coroutines that resume each other would otherwise keep the ready queue non-empty forever and `run()` would never return, starving every watcher and wedging the `VirtualCore` driving it. The cap is per turn, not per coroutine — anything scheduled past it simply runs on the next turn, so nothing is dropped or reordered. A `run()` with no flag may never reach the end of its turn: it does the same three things, in the same order and under the same cap, at every iteration of the loop (since 3.4, Huly QB-1350; until then a coroutine it woke was resumed once the run had ended). It takes the loop's dispatch for that (`ev_set_invoke_pending_cb()`) and gives it back to libev's own as it returns: a program that sets one of its own on a listener's loop loses it there.
<!-- src: qb/src/qb/io/async/listener.h:1808 (deferred drain), :1810-1829 (why the coroutine drain is bounded), :1846 (kMaxCoroutineResumesPerTurn = 65536) -->

> A turn **nested inside a coroutine drain** resumes nothing in that last step. Library code that pumps the loop from a coroutine body — `Redis::await()`, `Transaction::await()` — runs `run()` while `CoroutineScheduler::run_ready()` is on the stack, and a `run_ready()` nested in a drain returns `0` at once: the pass runs its watchers and deferred callbacks and leaves the coroutines it made ready to the enclosing drain, which resumes them once the running coroutine yields. Until 3.3 that guard asserted, so a debug build aborted (Huly QB-253). It lives in the scheduler and not in `run()` on purpose: `run()` is inlined into the core's loop (`VirtualCore::__workflow_loop__`), and a condition added there reshaped the whole hot loop — +3 % on the pure actor pass, measured.
<!-- src: qb/src/qb/io/async/coroutine/scheduler.h:1089-1115 (the nested drain: why it returns 0, the guard); qb/src/qb/io/async/listener.h:1831-1838 (the call site) -->

The measurement behind that cap is worth keeping in mind, because it is what makes the failure mode concrete rather than theoretical: before the bound, a single `run(EVRUN_NOWAIT)` turn executed **2,000,000 ping-pongs in 162 ms** and only returned because the probe's loops were finite (`src/qb/io/async/listener.h:1821-1822`). An unbuffered `channel<T>` producer/consumer pair with no I/O await in the cycle is enough to produce that shape. `CoroutineScheduler::run_ready()`'s own default stays unbounded, for the teardown drains that genuinely must empty the queue (`src/qb/io/async/coroutine/scheduler.h:1088`).

### A defer that defers

When it begins, the drain counts the entries the queue holds: that many are *left to it*, one fewer with each it takes. What one of its callbacks runs that takes the whole queue — a drain of its own, a `clear()` — leaves it none (`_drain_queued()` in `src/qb/io/async/listener.h`). A callback that itself calls `defer()` is therefore *not* run in the same drain, and not in the same call either: a non-blocking turn has the one drain, and under a blocking run `_on_defer_wake` re-arms the hook with a zero-delay one-shot instead of re-feeding it, because a fed event would land in the pass that is still draining (`src/qb/io/async/listener.h:778-793`) — until that one-shot fires, no drain takes the queue (`src/qb/io/async/listener.h:1072-1073`). A `defer()` chain advances one turn at a time and cannot starve the loop. A callback that calls `listener::current.clear()` ends the drain it runs in, and every drain on the stack with it: nothing is left to any of them, and what the callback defers after the clear is the next turn's (`_drop_deferred()`, same file).

The drain's body is out of line behind an inline emptiness test (`src/qb/io/async/listener.h:1054-1059`): `run()` is inlined into every core's pass, and the queue's walk, the call through `std::function` and the exception scope inlined with it were register pressure on a pass that finds nothing queued.

The drain contains exceptions, and logs each with its `what()` (since 3.4, Huly QB-1283: dropped without a word, as a `callback()`'s was): a callback that throws would otherwise unwind through libev's C frames, which is undefined behaviour (`src/qb/io/async/listener.h:1085-1093`). It is *not* refused when another drain is already on the stack — until 3.4 an RAII flag refused it — and that is the next section.

### A deferred callback that runs the loop

A deferred callback may pump the loop itself — `run_sync()`, `run_until()`, the member `run()`, a module's `await()`. A standalone program or a test does that; an actor does not ([the rule](#the-rule)). That pump is a turn of its own, nested in the callback's, and its drain takes **everything queued at that moment**, in queue order, each callback once: the callbacks queued behind the one that pumps — what was left of the enclosing drain's snapshot — and those queued meanwhile. The enclosing drain, whose snapshot the nested one took whole, ends when its callback returns, and never runs a callback queued after it began: the drain that takes the queue says so to the one that encloses it (`_end_drain()` in `src/qb/io/async/listener.h`).

So **a deferred callback can run while another is on the stack**, exactly as a watcher's handler can under a loop run from a handler. What a callback relies on across a pump of its own — an iterator, a lock, "nobody else touches this yet" — is the callback's to protect. Such turns nest as deep as the callbacks pump: N queued callbacks that each pump the loop are N turns deep on the stack when the last one runs, and the stack is the only bound.

Until 3.4 a nested `run()` drained nothing. A callback that waited by pumping for something `defer()` was to deliver — a connect refused at once is delivered that way — span for ever: the queue was never empty, so the pump never parked, and never drained, so it was never empty (Huly QB-1246).

Under a blocking run nothing queued waits on the poll. A `run(EVRUN_ONCE)` that has something to run when it is called — a deferred callback, a ready coroutine, an event fed to the loop — runs it and returns without waiting (since 3.4, Huly QB-1349); a turn run from inside a coroutine resumes none, and waits whatever coroutine is ready. `defer()` feeds the in-loop drain unless the caller is a callback that drain is running — what is deferred there is served by the drain's own re-arm, or by the tail of the pump it was deferred in (`src/qb/io/async/listener.h:1904-1905`) — and a blocking turn opened from a callback being drained hands the queue to that drain on entry (`src/qb/io/async/listener.h:831-832`). While a blocking run is on the stack the in-loop drain serves every pass of the loop, those of a non-blocking pump run from one of its handlers included; there two generations are a poll of the loop apart.

One thing a deferred callback cannot do is destroy the listener that is draining it and then return: the drain, and the `run()` under it, are member functions of that object. The process stops on a line that says so (`src/qb/io/async/listener.h:1102-1103`); until 3.4 the drain went on reading the freed listener. A callback that *ends* the process (`exit()`) never returns there, and is not concerned.

### A break is kept for the run it is for

`async::break_parent()` — `listener::break_one()` — is for the innermost run that only a break ends: `run()` with no flag, `async::run()`. The loop itself holds a break for the `ev_run` in progress only, and a pump begins one at every pass. A break asked while a handler or a deferred callback of the run pumped, or before one pumped in the same iteration, was lost at the pump's next pass until 3.4, and the run never ended; and since a nested turn drains the deferred queue, a callback queued behind one that pumps now runs inside that pump, where it used to run after it. So the run **keeps** the request (`src/qb/io/async/listener.h:1942-1951`, `:879-959`) and ends, before it polls again, once whatever pumped has returned to it:

- a deferred callback of the run, whatever it pumped with;
- a watcher's handler that pumped with the library's pumps — `async::run(flag)`, `run_once()`, `run_until()`, `run_for()`, `run_sync()`, `listener::run_once_for()`, a module's `await()` — or with `EVRUN_ONCE` turns;
- a pump written by hand over `listener::current.run(EVRUN_NOWAIT)` in a handler, when it ends with `listener::current.relay_break()` (`src/qb/io/async/listener.h:1965-1968`). Without that call the run does not end when the handler returns: the request stays kept, and is said again the next time the run itself drains a deferred callback or one of the pumps above returns to it.

The request is said to the loop again only from the run that keeps it, and only when the loop holds no break at that moment (`src/qb/io/async/listener.h:964-967`). Under a pass of another pump a break would end that pass and nothing else — before it polls, when it is said as the pass begins — so nothing is said there, and the pump relays once it has returned to the run. And `loop().break_loop(ev::ALL)`, the loop's own call, is never narrowed: while the loop holds it, neither `break_one()` nor a kept break writes over it. It is not kept either.

Two precisions. A run of that kind opened under another is ended by its own break alone, and a break the outer one keeps is the outer one's still when the inner one has ended. A break names no run, though: a deferred callback that such an inner run drains — everything queued when it began is handed to it, a callback queued behind the one that opened it included — asks its break of the *inner* run. With no such run on the stack — a pump at the top, a core's passes — a break ends the pass in progress, as before; it is not held for a later run.

### Who turns the crank

| Context | What drives the loop |
|---|---|
| Under `qb-core` | `qb::Main` starts one `VirtualCore` thread per core, and each calls `listener::current.run(EVRUN_NOWAIT)` once per pass, and only when there is work: the gate is `listener::has_work()` — a referenced active watcher, a pending event, an outstanding `defer()`, a ready coroutine or a completed spawned frame still to free — so a pure-actor core with no live qb-io object skips the pass entirely, and still pumps when a bare `defer()` is outstanding (`src/qb/core/VirtualCore.cpp:1124-1128`; `src/qb/io/async/listener.h:2062-2065`). |
| Standalone | You call `run()`, `run_once()` or `run_until()` yourself. |

Every timed API on this page takes a `qb::duration` (a `std::chrono::nanoseconds` span) or any `std::chrono::duration`, which converts implicitly. There is no `double`-seconds overload anywhere on the public surface.

The free functions all operate on `listener::current`:

| Function | Behaviour | Declared |
|---|---|---|
| `async::run(int flag = 0)` | One turn with a libev flag. `0` blocks until the loop is broken or nothing is left to wait for: no active watcher, and nothing that a deferred callback or a coroutine queued before the call has started. Returns the number of events invoked. | `listener.h:2501` |
| `async::run_once()` | `run(EVRUN_ONCE)` — wait for and process one block of events; no wait when something is ready to run already. | `listener.h:2548` |
| `async::run_until(bool const &status)` | `run(EVRUN_NOWAIT)` while `status` holds; a pass that invoked nothing parks the loop in its backend until a watcher fires — io readiness, a timer — or 1 ms, whichever comes first, so a reply is read at poll latency and an idle loop neither spins nor sleeps blind. Flip `status` on the loop thread (a handler, a callback, a coroutine): it is read unsynchronised. | `listener.h:2563` |
| `async::break_parent()` | Ask the innermost `run()` that only a break ends to return. The request is kept across a pump ([below](#a-break-is-kept-for-the-run-it-is-for)). | `listener.h:2596` |
| `async::defer(func)` | Queue `func` for the tail of this turn. | `listener.h:2529` |
| `async::run_for(qb::duration)` | Pump the loop and the scheduler for a `steady_clock`-measured window, then return. | `coroutine/utils.h:233` |
| `async::run_sync(Awaitable&&)` | Spawn an awaitable and pump until it completes, returning its result. | `coroutine/utils.h:307` |

> **`run_once()` and timerfd.** When libev is built with timerfd-based time-jump detection (`QB_EV_USE_TIMERFD=ON`, off by default) and only `ev_io` watchers are active with no heap timers (`timercnt == 0`), a bare `EVRUN_ONCE` can block for libev's internal maximum wait time — on the order of 10⁶ seconds. In a pump loop, prefer `run_until`, `run_sync`, `run_for` or `run(EVRUN_NOWAIT)`: the three drivers park through `run_once_for()`, whose cap is a heap timer, so that wait is never computed (`src/qb/io/async/coroutine/utils.h:330-337`), and `listener::clear()`'s flush avoids `EVRUN_ONCE` for exactly this reason (`src/qb/io/async/listener.h:1412-1415`).

## `run_sync` and `run_for` block the calling thread

These two are the bridge from ordinary synchronous code into the coroutine world, and they are the one part of qb-io whose correct use cannot be decided from the signature. The mechanism is simple and it is worth knowing exactly.

`run_sync(awaitable)` spawns the awaitable on this thread's scheduler and then runs a `pump` loop until a captured `done` flag flips (`src/qb/io/async/coroutine/utils.h:320-340`). The pump calls `listener::current.run(EVRUN_NOWAIT)` up to 16 times per pass while coroutines are ready, and otherwise parks the loop in its backend for at most 1 ms — the watcher the awaitable waits on ends the park at poll latency, so an awaited reply resumes the coroutine when it arrives, not a millisecond later. `run_for(d)` is the same shape without a completion condition: it pumps until a `steady_clock` deadline, parking a turn that ran nothing until a watcher fires, the deadline or 1 ms (`src/qb/io/async/coroutine/utils.h:233-272`).

So while `run_sync` is running, **the loop keeps turning**: sockets are serviced, timers fire, deferred callbacks drain, coroutines resume. What does *not* happen is everything the caller would have done after returning.

### The guard, and what it actually checks

Both open with `ensure_not_inside_ready_drain(...)` (`src/qb/io/async/coroutine/utils.h:310`, `:234`). That guard asks exactly one question — is this scheduler currently inside `CoroutineScheduler::run_ready()`? — and the flag it reads, `in_run_ready_`, is set by an RAII guard scoped to `run_ready()` and to nothing else (`src/qb/io/async/listener.h:2475-2488`; `src/qb/io/async/coroutine/scheduler.h:1116-1125`, `:1236-1239`). When it fires it asserts in debug and throws `std::logic_error`.

That covers exactly one case, and covers it well:

- **A coroutine body** is resumed *by* `run_ready()`, so `in_run_ready_` is set. Calling `run_sync`, `run_for`, `run`, `run_once` or `run_until` from inside a coroutine throws. This is the case the guard exists for, and it is genuinely diagnosed.

It does not cover the case people actually hit:

- **An actor event handler** does not run under `run_ready()`. `VirtualCore::__workflow__` calls `listener::current.run(EVRUN_NOWAIT)` **first** — and `run()` is where `run_ready()` lives — and only *after that call has returned* does it reach `__flush_all__()` and `__receive__()`, which is what dispatches actor handlers (`src/qb/core/VirtualCore.cpp:1124-1128`, `:1140-1144`). During any actor handler `in_run_ready_` is false, the guard passes, and `run_sync` proceeds: **no assertion, no throw, no log, no trace.**

### What blocking the calling thread costs, and when it costs nothing

The pump runs *on whatever thread called it*. Everything therefore turns on whose thread that is.

**Outside the actor engine, that thread is yours.** A `main()`, a test fixture, a CLI, a setup step before `qb::Main::start()` — nothing else is scheduled on it, there is no core to freeze, and blocking it until an awaitable completes is the honest spelling. The framework's own best statement of this is a comment in an example:

> *Pre-engine setup: there is no actor loop yet, so we drive a coroutine to completion synchronously.*
> — `examples/07-applications/02-auction-house/src/main.cpp:52-53`

**Inside an actor handler, that thread is the `VirtualCore`.** Until the awaitable completes, this core never returns to its workflow loop: no `__flush_all__()`, no `__receive__()`, no `LoopEvent` tick, no actor reaping (`src/qb/core/VirtualCore.cpp:1142-1144`). Every actor on the core is frozen.

And because the core stops draining its own mailbox, peers pushing to it eventually find the ring full. A `try_send` that fails on a QoS-guaranteed event makes the sender partial-bail and retry next pass — at once when the sender has inbound work of its own and the blocked core has taken nothing over two refusals, after a bounded backoff otherwise — so the stall propagates outward as backpressure; a QoS-0 event is simply dropped (`src/qb/core/VirtualCore.cpp:2288-2393`).

The failure is *hard to notice*, which is why it needs prose rather than a warning box. Watchers and coroutines keep firing inside the pump, so a sanity check that "the socket still responds" passes. The only symptom is actor latency.

`co_await` is structurally different: `await_suspend` returns, the stack unwinds through `run_ready()` → `run()` → the VirtualCore, and every other actor and session on that core gets its turn while this coroutine is parked. **Coroutine-first is a throughput property, not a style preference.**

### The rule

> **`run_sync` and `run_for` appear only where the calling thread is yours to block.**

That is a scope test, not a prohibition. A page, a test or an example that shows `run_sync` should say in one line whose thread is being blocked and why that is legitimate there. Inside an actor, `co_await` — through `Actor::spawn` and the free `qb::ask` — is the only correct form; the annotated side-by-side call chains live on [Async in actors](../5_core_io_integration/async_in_actors.md), and the full coroutine surface is on [C++20 coroutines](./coroutines.md).

## Registering a watcher

`listener::current.registerEvent<_Event, _Actor, _Args...>(actor, args...)` binds a libev watcher, a handler object and the loop together (`src/qb/io/async/listener.h:1671`):

- `_Event` — the qb-io event type (`event::io`, `event::timer`, `event::file`, `event::signal<Sig>`), each wrapping one libev watcher.
- `_Actor` — the handler instance, which must define `on(_Event&)`.
- `_Args...` — forwarded to the libev watcher's `set()` (an fd and `EV_READ`/`EV_WRITE` for `event::io`).

You rarely call it. The CRTP bases — `async::input`, `async::output`, `async::io`, `async::with_timeout`, `async::file_watcher`, `async::directory_watcher` — register in their constructors and unregister in their destructors, through the common base `async::base<_Derived, _EV_EVENT>` (`src/qb/io/async/io.h:384`, ctor `:393`, dtor `:402`).

Four properties of that machinery are worth knowing because they show up in crash reports rather than in signatures:

- **Registration is O(1) and allocation-free in steady state.** Handlers are linked into an intrusive doubly-linked list owned by the listener — the links live on `IRegisteredKernelEvent` itself, so there is no hash table and no per-registration node (`src/qb/io/async/listener.h:1139`, `:1140`). Each `RegisteredKernelEvent<E, A>` instantiation draws from its own thread-local LIFO freelist whose blocks are re-linked in place, so churn performs no `malloc`/`free` (`src/qb/io/async/listener.h:406-413`). The freelist is drained at thread exit, and a `delete` that runs *after* that finds it closed and goes straight to the global allocator — which is what stops a joined worker thread from leaking the watcher `~listener` frees on its way out (`src/qb/io/async/listener.h:416-428`).
- **Dispatch checks liveness when the handler exposes it.** `invoke()` calls `_actor.on(_event)` only if `_actor.is_alive()` is true, when the handler type has that member at all (`src/qb/io/async/listener.h:333-340`). That is how a killed actor stops receiving watcher callbacks without every watcher having to be unregistered first.
- **Exceptions are contained at the dispatch boundary, once.** `listener::on` wraps `invoke()` in `try { … } catch (...)` and logs a warning with the exception's `what()` (`src/qb/io/async/listener.h:1631-1647`). It holds the leaf handlers -- the timer of an object of one's own that is not an io (a `callback()`'s or a `scoped_callback()`'s contains its own, with its own line), a signal's, a directory observer's -- and the first exception a QUIC endpoint held under its `on(io)` or `on(timer)`. An io object's own handlers are contained earlier, where the io calls them (Huly QB-1283): a connection whose `on(message)` (through its protocol), `on(pending_read)`, `on(eof)`, `on(pending_write)`, `on(eos)` or own `with_timeout` timer throws ends as if the handler had called `disconnect(disconnect_reason::handler_error)` there; a datagram object drops that datagram and goes on, a file watcher skips that message and reads on, an acceptor goes on listening -- its own timer too --, a QUIC endpoint holds what an event handler throws -- the close of a failed transport included, a write flush's too --, delivers its whole batch, reaps and finishes its own work, then lets the first exception go on from its outermost call (`endpoint::call_scope`; here, the loop), and an `on(StreamSession&)` that throws refuses that admission. Those frames have steps after the handler that an exception unwinding to here would skip, and some are `noexcept`, where it terminated the process. This is not defensive style: libev is compiled as C, so letting an exception unwind through `ev_invoke_pending`/`ev_run` skips libev's own epilogue and is a hard failure on toolchains that emit no unwind info for C. It also strands the re-entrancy chain `clear()` reads on a destroyed stack frame.
- **`clear()` detaches, it does not delete.** Each `async::base` holds a *reference* to its embedded event, so deleting the wrapper while the owning object is alive would leave a dangling `_async_event`; the owner's destructor performs the final unregister and delete (`src/qb/io/async/listener.h:1453-1519`). The one exception is a loop-owned self-deleting handler — an `async::callback` `Timeout` whose one-shot never fired — which `clear()` destroys through the owner hook it registered, unless that handler's `invoke()` is currently on the call stack, in which case the in-flight `delete this` reclaims it (`src/qb/io/async/listener.h:1485-1504`).

## Choosing a continuation primitive

Four primitives answer "run this later", and they differ in ways the names do not advertise. Pick from the mechanism.

| | `defer(f)` | `callback(f)` | `callback(f, d > 0)` | `scoped_callback(f, d)` |
|---|---|---|---|---|
| When it runs | tail of this loop turn | **inline, right now** | after a real delay `d` | after a real delay `d` |
| Re-entrant from a handler | never | **always** | no | no |
| Safe to destroy the object the handler is running on | yes | no | not deterministically | not deterministically |
| Cancellable | no (it runs this turn) | n/a | no | `handle.reset()` / `handle->cancel()` |
| Ownership | listener-owned queue entry | none | self-deleting `Timeout<std::decay_t<F>>`, its own copy of `f` | caller-owned `unique_ptr<ScopedTimeout<std::decay_t<F>>>`, its own copy of `f` |
| Heap traffic in steady state | one `std::function` per call | none | zero (freelist) | one allocation per call |

<!-- src: qb/src/qb/io/async/listener.h:2529 (defer), qb/src/qb/io/async/io.h:1833 (callback inline), :1849 (callback delayed), :1954 (scoped_callback), :1968 (scoped_callback timed) -->

A fifth shape does not belong in that table because it is not a one-shot: [`with_timeout<Derived>`](#inactivity-timeouts-with_timeoutderived) is a member timer that lives with the object and measures from the last activity rather than from arming.

### `callback(f)` does not defer

This is the sharpest edge on the page, and the header says so itself. `callback(_Func&&)` is `func();` — the whole body (`src/qb/io/async/io.h:1833-1835`). `callback(f, d)` with `d <= 0` likewise calls `func()` and returns (`src/qb/io/async/io.h:1855-1858`). Only a positive duration allocates a `Timeout<std::decay_t<_Func>>` that fires once and deletes itself — holding its own copy of the callable, copied from a named one and moved from a temporary (`src/qb/io/async/io.h:1865`); before 3.3 a named callable was held by reference and fired through it after the caller's object was gone (Huly QB-972).

So a handler that calls `callback([this]{ delete this; })` to "schedule cleanup" frees itself *while its own handler is still on the stack*. And `callback(f, 1ms)` does not fix it — it only hides the race behind a timer.

The delayed path refreshes libev's cached "now" before arming — every `event::timer::start()` does (`src/qb/io/async/event/timer.h:84`), and `with_timeout`'s constructor, which `callback(f, delay)` goes through, arms that way. It matters more than it sounds: libev caches the monotonic time at loop-iteration boundaries, and since 3.2 a core that has nothing to fire does not run the loop at all (QB-190), so a thread that has been out of the loop for a while — one that just returned from a blocking `sleep_for`, or simply a core whose last timer fired a minute ago — would otherwise compute the expiry against a stale base and fire the timer on the very next `ev_run`.

### `defer(f)` is the one that breaks re-entrancy

`defer(func)` queues `func` to run **once, at the tail of the current loop turn** — after every libev watcher for that turn has returned, never inline from the call: once the handler that deferred it has unwound, or, if that handler pumps the loop itself, at the tail of a turn it runs. It is the correct primitive whenever a handler must **destroy or replace the object it is currently running on**, the canonical case being a reconnect that frees and recreates its own connection.

The deferred closure must retain any object it will touch. A raw `this` capture can dangle if
the handler destroys or replaces that object before the tail of the turn. For a connection
managed by `std::shared_ptr` and `std::enable_shared_from_this`, capture its owner:

```cpp
// src: derived from qb/src/qb/io/async/listener.h:1892 (listener::defer)
void on(qb::io::async::event::disconnected const &) {
    auto self = shared_from_this();
    qb::io::async::defer([self] { self->reconnect(); });
}
```

An io object can also be destroyed right inside its own handler when its class derives, publicly, from `qb::io::async::destructible_in_handlers<T>` and names itself to it, as a class names itself to `std::enable_shared_from_this<T>` (3.4, `<qb/io/async/destructible.h>`, Huly QB-1284): `class Client : public qb::io::use<Client>::tcp::client<>, public qb::io::async::destructible_in_handlers<Client>`. A subclass of `Client` inherits this opt-in. A virtual base also works for `Client` itself. Only `Client` can construct it, so use the non-virtual form above if another class will derive from `Client`. The opt-in covers a standalone object only -- the class named to `io<T>`, `tcp::client<T, Transport>`, `tcp::ssl::client<T>`, `udp::client<T>` or `udp::server<T>` -- and every other one does not compile, with a message that says what to write (`src/qb/io/async/destructible.h:478-503`): a base that is not public, a class derived from the one named to qb's template that names itself, a class that is no io object the opt-in covers (an `input<>`, an `output<>`, a `buffered_io<>`, a file watcher, a mixin), a server's session; a class that names another class's base, or derives directly from `detail::handler_destructible` -- the base's own base --, has no constructor. The functions of qb that run the object's handlers, or code of the program for it -- the io dispatch, `dispose()`, its `with_timeout` timer, `clear_protocols()`, `reset_for_reconnect()`, a `protocol_pass()` -- hold a frame of it: a record on the frame's own stack that the object points at and the base's destructor marks, and every place that reads the object after a handler, or after a protocol's destructor, reads that record first and returns (`src/qb/io/async/destructible.h:254-298`, `src/qb/io/async/io.h:6504`). Destroyed in `on(message)`, `on(event::pending_read&&)`, `on(event::eof&&)`, `on(event::pending_write&&)`, `on(event::eos&&)`, `on(event::disconnected&&)`, `on(event::dispose&&)` or its timer, it gets no later handler of that dispatch, neither `on(event::disconnected&&)` nor `on(event::dispose&&)`, and no close after its peer: its destructor stops the watcher and closes the socket. So may the destructor of a protocol qb ends for it -- those a dispatch retired, those `clear_protocols()` or `reset_for_reconnect()` ends, those the end of a `protocol_pass()` ends -- and what a call held under a `protocol_pass()` runs; a protocol's constructor, `getMessageSize()`, `reset()` and `not_ok()` must destroy nothing. The TLS context callbacks `on_verify`, `on_keylog` and `on_sni` run inside the TLS library and must keep the object alive until it returns. A pass must end before its enclosing frame. Debug builds check this when the frame ends while the object is alive. A handler or a teardown hook that throws after it destroyed its object is logged as that: "its object was destroyed by it". A function of the class's own that calls `disconnect_now()` -- which runs `on(event::disconnected&&)` before it returns -- holds a `frame` (`const frame scope{*this};`) and reads its `destroyed()` before the object. Without the base the rule stays what it was: `on(event::dispose&&)` is the one handler that may free its object (`src/qb/io/async/io.h:6817-6828`), and such a type compiles exactly what it compiled before. A QUIC endpoint answers the same act otherwise: destroyed under one of its frames, it stops the process ([QUIC transport](./quic_transport.md)).

Captured state is released when the callback fires **or** when the loop is torn down (`listener::current.clear()`), whichever comes first — so a `shared_ptr` capture keeps its target alive exactly that long, leak-free (`src/qb/io/async/listener.h:1860-1863`). `clear()` releases those closures by *swapping* the queue out rather than clearing it in place, because releasing a capture runs arbitrary destructors and one of them may `defer()` again; after the swap the member is empty, so a re-entrant defer lands in a fresh queue (`src/qb/io/async/listener.h:1120-1126`). That queue is dropped too: `clear()` runs no deferred callback, and drops the ones deferred while it tears down — by a released closure, by a loop-owned timer it destroys and the state its callable captured, by what its flush passes resume. It holds the queue for the whole call, so no drain runs and `defer()` does not feed the in-loop hook, and drops the queue again on its way out (`src/qb/io/async/listener.h:1438-1449`, `:1520`). Until 3.3 its flush passes ran the work deferred after its first purge (Huly QB-276).

Same-thread only. A `defer()` issued from *inside a coroutine* — which runs after the drain — fires on the next turn.

### `scoped_callback` when you need the handle back

`scoped_callback` (`src/qb/io/async/io.h:1954`) is the RAII counterpart to `callback`. It returns a `std::unique_ptr<ScopedTimeout<std::decay_t<_Func>>>` the caller owns; destroying or resetting the pointer stops the watcher and releases its registration, with no self-delete involved. Like `callback`, it takes a named callable or a temporary and keeps its own copy (a named one did not compile before 3.3, Huly QB-295).

```cpp
#include <qb/io/async.h>
#include <chrono>
#include <iostream>

using namespace std::chrono_literals;

// Schedule work in 2 seconds, keeping a cancellation handle.
auto handle = qb::io::async::scoped_callback([] {
    std::cout << "2 seconds elapsed\n";
}, 2s);

// Cancel before it fires — stops and unregisters the watcher cleanly.
handle.reset();
```

A timeout of zero or less fires the callable inline at construction (matching `callback`'s immediate semantics, but for an exception: `callback()` run inline lets it reach its caller, `ScopedTimeout`'s constructor contains and logs it and its caller goes on) and marks the timer as fired. `ScopedTimeout` also exposes `fired()` (`src/qb/io/async/io.h:1911`) and `cancel()`, which sets the timeout to `qb::duration::zero()` (`src/qb/io/async/io.h:1917`).

> **Both timer wrappers contain exceptions, and say so.** `Timeout::on` and `ScopedTimeout::on` invoke the callable inside `try { _func(); }`, and their `catch (...)` logs what it caught at WARN with its `what()` (`src/qb/io/async/io.h:1802-1806`, `:1930-1934`; since 3.4, Huly QB-1283: it was discarded without a word). It is not propagated — for the same libev-unwinding reason as the dispatch boundary above. Handle errors inside the callable.

A worked periodic-timer program, driving the loop directly:

```cpp
// src: derived from qb/tests/io/system/async/callback-dispatch.cpp
#include <qb/io/async.h>
#include <qb/system/time.h>
#include <atomic>
#include <chrono>
#include <functional>
#include <iostream>

using namespace std::chrono_literals;

int main() {
    std::atomic<bool> running{true};

    // Reschedule from inside the callback to build a periodic task.
    std::function<void()> tick = [&] {
        std::cout << "tick at " << qb::to_iso8601(qb::wall_now()) << '\n';
        if (running)
            qb::io::async::callback([&] { tick(); }, 1s);
    };
    qb::io::async::callback([&] { tick(); }, 1s);

    // One-shot stop after 5 seconds.
    qb::io::async::callback([&] {
        running = false;
        qb::io::async::break_parent();
    }, 5s);

    // Blocks until break_parent() runs or no active watchers remain.
    qb::io::async::run();
    // One tick can still be pending, and it refers to these locals. Here main returns and
    // the loop never runs again. Where the loop goes on, keep the timer in a scoped_callback.
    return 0;
}
```

## Inactivity timeouts: `with_timeout<Derived>`

`with_timeout<Derived>` (`src/qb/io/async/io.h:422`) is a CRTP base that gives a class a resettable deadline. It is the mechanism behind session idle-timeouts, and it is the one timer here that measures *from the last activity* rather than from arming.

```cpp
// src: derived from qb/tests/io/system/async/timer-timeout.cpp (CountingTimer)
#include <qb/io/async.h>
#include <chrono>

using namespace std::chrono_literals;

class IdleHandler : public qb::io::async::with_timeout<IdleHandler> {
public:
    explicit IdleHandler(qb::duration timeout = 100ms)
        : with_timeout(timeout) {}

    // Called when the inactivity deadline is reached.
    void on(qb::io::async::event::timer const &) {
        // Handle the timeout: close a connection, fail an operation, etc.
    }

    void on_activity() {
        updateTimeout(); // Reset the countdown on each activity.
    }
};
```

- **Constructor.** `with_timeout(qb::duration timeout = std::chrono::seconds(3))` starts the timer when `timeout > 0`; a non-positive value leaves it disabled (`src/qb/io/async/io.h:432-437`).
- **`updateTimeout()`** reads the loop's clock -- `ev_clock_now()`, the one its timers run on -- and records it as the last activity (`src/qb/io/async/io.h:446`). It does **not** re-arm the watcher — which is the point: you can call it on every byte received without touching the timer heap.
- **The watcher fires, then re-arms itself if it was premature.** The internal handler computes `_last_activity - ev_clock_now() + _timeout`; if that is still positive, activity was more recent than the deadline, so it re-arms for exactly the remaining interval and your `on()` is *not* called (`src/qb/io/async/io.h:484-524`). One timer, no re-arming per byte, exact deadline semantics -- on the loop's clock, so a step of the time of day between the activity and the fire neither shortens the timeout nor lengthens it (Huly QB-1194). With no activity recorded the fire is the timeout itself, whatever armed it, and no clock is read (`src/qb/io/async/io.h:504`).
- **`setTimeout(qb::duration)`** changes the period and restarts; `qb::duration::zero()` disables (`src/qb/io/async/io.h:458`). **`getTimeout()`** returns the configured period, zero when disabled (`src/qb/io/async/io.h:474`).
- **Your handler receives an lvalue.** The base forwards with `Derived.on(event)` (`src/qb/io/async/io.h:501-567`), so implement `on(event::timer const&)` or `on(event::timer&)`. An `on(event::timer&&)` rvalue handler will not bind.

## Watching the filesystem

`file_watcher<Derived>` (`src/qb/io/async/io.h:1989`) and `directory_watcher<Derived>` (`src/qb/io/async/io.h:2260`) wrap an `event::file` — a libev `ev::stat` watcher — to watch a path for attribute changes such as size or modification time.

```cpp
#include <qb/io/async.h>
#include <chrono>
#include <filesystem>
#include <iostream>

using namespace std::chrono_literals;

class LogTail : public qb::io::async::directory_watcher<LogTail> {
public:
    explicit LogTail(std::filesystem::path path) {
        // Where the path is polled, stat() it every 500 ms (inotify wakes it at once on a local Linux filesystem).
        start(path, 500ms);
    }

    void on(qb::io::async::event::file const &event) {
        if (event.attr.st_nlink == 0) {
            std::cout << "path removed\n";
            disconnect(); // Stop watching.
            return;
        }
        if (event.attr.st_mtime != event.prev.st_mtime)
            std::cout << "attributes changed, size " << event.attr.st_size << '\n';
    }
};
```

- **`start(std::filesystem::path const&, qb::duration interval = 100ms)`** begins watching (`src/qb/io/async/io.h:2082`, `:2291`). `interval` is the polling cadence **where the path is polled** — macOS, Windows, and a Linux path on a filesystem libev does not know to be local; there, shorter is more responsive and costs more CPU, and libev raises anything under ~0.107 s to that floor. On a local Linux filesystem inotify wakes the watcher at once and `interval` is unused. Either way the event is two `stat`s, never an inotify record ([the details](./gaps.md#file-io-is-watched-metadata-plus-a-blocking-read)).
- **The watcher owns the path string.** `ev_stat` stores the path *pointer* without copying it, so `start()` copies the path into a member `std::string` that lives as long as the watcher (`src/qb/io/async/io.h:2081-2093`, member at `:2199`). You may safely pass a temporary.
- **`disconnect()`** stops the watcher (`src/qb/io/async/io.h:2102`).
- **The payload** carries `attr` (the current `ev_statdata`) and `prev` (the previous snapshot), both members of the libev watcher (`src/qb/ev/ev.h:459-460`). `attr.st_nlink == 0` means the path is gone.

The difference between the two: `file_watcher` also **reads and frames file content** (`do_read == true`, `src/qb/io/async/io.h:2002`). When the watched file grows, its internal handler calls `read_all()` (`src/qb/io/async/io.h:2135`), which loops `read()` → the active `IProtocol`'s `getMessageSize()`/`onMessage()` → `flush()` until the file is drained, enforcing `max_message_size()` on the way. `directory_watcher` (`do_read == false`) only forwards the notification. `async::file<Derived>` (`src/qb/io/async/file.h`) composes `file_watcher` with `transport::file`.

The read inside `read_all()` is a **blocking** `sys::file::read`, and a size *decrease* on the watched path makes the handler `lseek` back to the start (`src/qb/io/async/io.h:2232-2233`). Both are capability limits rather than bugs, and both matter on a `VirtualCore` — see [What has no coroutine form](./gaps.md#file-io-is-watched-metadata-plus-a-blocking-read).

## The event vocabulary

`qb-io` delivers strongly-typed event structs (`src/qb/io/async/event/all.h`). Components deriving from `async::input`, `output` or `io` react by declaring `on(SpecificEvent&&)`.

| Event type | Trigger | Backed by | Key fields |
|---|---|---|---|
| `disconnected` | Connection closed or I/O error | — | `int reason`, `std::error_code error_code`, `std::string message` |
| `input_drained` *(alias `eof`)* | Input buffer fully consumed — **not** an end-of-stream signal | — | — |
| `eos` | Output buffer fully flushed — also the answer to an empty arm (`ready_to_write()` with nothing queued), on every transport | — | — |
| `file` | Watched file/directory attributes changed | `ev::stat` | `ev_statdata attr`, `ev_statdata prev` |
| `handshake` | Transport handshake complete | — | — |
| `io` | Raw fd readiness | `ev::io` | `_revents` carries `EV_READ`/`EV_WRITE` |
| `pending_read` | Unprocessed bytes remain in the input buffer | — | `std::size_t bytes` |
| `pending_write` | Unsent bytes remain in the output buffer | — | `std::size_t bytes` |
| `signal<Sig>` | OS signal caught | `ev::sig` | — |
| `timer` *(alias `timeout`)* | Timer or inactivity timeout expired | `ev::timer` | — |
| `extracted` | Connection extracted from an I/O handler | — | — |
| `dispose` | Component is about to be destroyed | — | — |

<!-- src: qb/src/qb/io/async/event/disconnected.h:94, eof.h:57, eof.h:68, eos.h:72, file.h:70, handshake.h:49, io.h:51, pending_read.h:60, pending_write.h:66, signal.h:82, timer.h:64, timer.h:108, extracted.h:49, dispose.h:86 -->

### Disconnect reason codes

`disconnected::reason` is a plain `int`, and the named constants are the `disconnect_reason` scoped enum over `int` (`src/qb/io/async/event/disconnected.h:45`). The integer backing is deliberate: applications pass their own positive codes through the same field.

| Code | Named constant | Set by |
|---|---|---|
| `0` | `peer_closed` | normal shutdown — peer closed, or the local side closed cleanly |
| `1` | `user_initiated` | a handler that closed the transport of its own object (since 3.4, Huly QB-1424); `disconnect()` from application code — including `disconnect(0)`, which is remapped (`src/qb/io/async/io.h:2940`) |
| `> 1` | *(application-defined)* | your code (`qbm-http` uses this range) |
| `-1` | `protocol_error` | the protocol marked itself `not_ok()`, in a handler or outside one, or there is none left -- a datagram object drops the datagram its protocol refuses, and goes on |
| `-2` | `message_too_large` | `getMessageSize()` reported more than `max_message_size()`, or more than the bytes actually buffered -- a datagram object drops that datagram, and goes on |
| `-3` | `buffer_overflow` | a read or write buffer would exceed its configured cap |
| `-4` | `handler_error` | an exception escaped one of the connection's handlers that qb-io dispatched (`on(message)` through its protocol, `on(pending_read)`, `on(eof)`, `on(pending_write)`, `on(eos)`, its own `with_timeout` timer, its server's `on(Session&)` hook) -- logged at WARN with its `what()`, the connection ended as by a `disconnect()` with this reason; it terminated the process before Huly QB-1283. A datagram object is not ended: it drops that datagram |

```cpp
void on(qb::io::async::event::disconnected &&ev) {
    using R = qb::io::async::event::disconnect_reason;
    switch (static_cast<R>(ev.reason)) {
        case R::peer_closed: // the peer's end: clean with no error_code; a reset or a TLS failure with one
            if (ev.error_code)
                std::cerr << "ended: " << ev.error_code.message() << '\n';
            break;
        case R::protocol_error:    /* bad frame */ break;
        case R::message_too_large: /* DoS guard */ break;
        case R::handler_error:     /* a handler threw: logged with its what() */ break;
        default:
            if (ev.error_code)
                std::cerr << "system error: " << ev.error_code.message() << '\n';
    }
}
```

`error_code` is populated only when the call that ended the connection failed — `disconnected::with_error(reason, errno)` builds a system error from `std::system_category()` (`src/qb/io/async/event/disconnected.h:127`) — or, over TLS, with what TLS recorded (since 3.4, `src/qb/io/async/teardown.h:517-532`, `:547-554`): a handshake that failed and a TLS error after it in `qb::io::ssl::openssl_category()`, OpenSSL's packed code with its reason in `message` ("certificate verify failed"); a stream ended without the peer's `close_notify` as `qb::io::ssl::error::stream_truncated`, which a protocol may tolerate where its own framing says the message is whole; a handshake the peer ended before it completed as `handshake_not_completed`; a call OpenSSL suspended for a callback qb never resumes as `unexpected_result`; and a TLS setup refused before any handshake as `setup_failed` (`src/qb/io/tcp/ssl/error.h:51-70`). Compare `error_code` with those values — `qb::io::ssl::error` is a scoped enumeration, which an `int` such as `reason` does not compare with. A transport of one's own that wraps the TLS socket and forwards neither `tls_failure()` nor `tls_failure_message()` is told `std::errc::protocol_error` in `std::generic_category()`; an end whose message cannot be built is told with its `error_code` and an empty `message`. After a TLS failure the object's `system_error()` answers the TLS marker (`qb::io::ssl::failure_marker`, `std::errc::protocol_error`): read the event's `error_code`. A protocol-initiated graceful close that DELIVERED reports **no** system error, deliberately, so a stale `errno` from an earlier non-fatal write is not surfaced as a failure (`src/qb/io/async/io.h:6746-6760`). One whose write the socket refused did not deliver: it reports that write's error (`EPIPE`...), on every transport, as does a `disconnect()` from a handler whose answer was refused, beside its reason (since 3.4, `:6235-6239`).

### Handler signatures, and the one that fails silently

- `void on(event::X&&)` — preferred. This is how the framework dispatches: `Derived.on(std::move(evt))`.
- `void on(event::X const&)` — accepted; binds to the rvalue.
- `void on(event::X&)` — **not** accepted for rvalue-delivered events, and it does not produce a compile error.

The last one deserves the emphasis. Dispatch of the optional events is gated on the `qb::has_on` concept, generated by `QB_DEFINE_METHOD_TRAIT(on)` (`src/qb/utility/type_traits.h:827`). It is satisfied only when `d.on(std::declval<event::X>())` compiles — an *rvalue* argument. A non-const lvalue reference cannot bind to it, so the concept is false, the `if constexpr` branch is compiled out, and your handler is simply never called. Nothing warns you. (`event::timer` delivered through `with_timeout` is the exception, and goes the other way: it arrives as an lvalue.)

The same silence has a second cause: **access**. The concept reads a requires-expression written inside the `has_method_on` struct that `QB_DEFINE_METHOD_TRAIT` generates, so it is access-checked *there*. A handler you declare `private` or `protected` is invisible to it — compiled out, never called — unless your class befriends that struct: `friend struct has_method_on<MyClass, void, qb::io::async::event::disconnected>;` per event, or `template <typename, typename, typename...> friend struct ::has_method_on;` for all of them. Befriending the base class that dispatches the event is **not** enough: the detection does not run in that class. `qb::has_own_on`, which the acceptor and `tcp::server` use, reads the same struct through `_qb_detect_own` (`src/qb/utility/type_traits.h:744-753`), so the one friend declaration serves both (Huly QB-252). `qb/scripts/check-handler-access.py` refuses both shapes — the lvalue handler and the unbefriended private one — across qb, the modules and the examples.

## Introspection

| Accessor | Reports | Declared |
|---|---|---|
| `nb_invoked_event()` | events invoked during the most recent `run()` — reset at the start of each call | `listener.h:1976` |
| `total_events_processed()` | cumulative events since the listener was created; never reset | `listener.h:2018` |
| `size()` | watchers currently registered | `listener.h:2029` |
| `has_deferred()` | whether any `defer()` callback is still queued | `listener.h:2043` |
| `backend()` | the libev backend actually in use, as an `EVBACKEND_*` value | `listener.h:1375` |
| `backend_name(b)` | that value as a human-readable string | `listener.h:1387` |
| `has_coro_scheduler()` | whether the coroutine scheduler has been created yet | `listener.h:2205` |
| `dispatch_timing()` | the timed watcher dispatches — count, total, last, max, recent worst — once `set_dispatch_timing(true)` was called; zero otherwise | `listener.h:2323` |

Both counters include deferred callbacks and coroutine resumes, not just libev watchers: `run()` adds this turn's count to each once, at its end (`src/qb/io/async/listener.h:1808`, `:1838-1841`).

**How long the dispatch takes** is the one figure a listener measures only when asked (Huly QB-165). `set_dispatch_timing(true)` hands libev, in place of its own `ev_invoke_pending`, a function that reads the monotonic clock around it, so each libev iteration's watcher callbacks — sockets, timers, signals, the cross-thread wake — become one timed span; `dispatch_timing()` returns them as a `qb::TimingStats`: count, total, last, max, and `recent_max`, the longest of the last one to two seconds — where a callback that blocks the loop shows. Off, libev calls its own dispatch through the same function pointer, so the option costs nothing; turning it off keeps what was recorded. The deferred callbacks and coroutine resumes `run()` drains after the dispatch are not part of the span. Under qb-core the core's whole pass is the better gauge: `CoreInitializer::setPassTiming()` ([engine](../4_qb_core/engine.md#counting-what-a-core-has-done)).

## Pitfalls

- **`init()` does not reset anything.** It is a no-op by design (`src/qb/io/async/listener.h:2455`). For a clean loop — tests, restarts — call `listener::current.clear()`.
- **`callback(func)` runs `func` inline.** So does `callback(func, d)` with `d <= 0`. If a handler must continue *after it unwinds* — above all if it must destroy or replace the object it is running on — that is `defer()`, not `callback()`, and not `callback(func, 1ms)`.
- **Timer callbacks contain exceptions, and log them.** `Timeout` and `ScopedTimeout` wrap the callable in `catch (...)`; so does the deferred drain, and so does the watcher dispatch boundary. An error that escapes your callable is logged at WARN with its `what()` -- with `QB_WITH_LOGGING`, the default (on stdout with `QB_STDOUT_LOGGING` instead; with neither, nothing is written) -- (until 3.4: the timers and the drain dropped it without a word), never propagated -- but for `callback()` run inline, which lets it reach its caller.
- **`run_sync` / `run_for` block the thread that calls them.** Legitimate in a `main()`, a test or a CLI; a defect inside an actor handler, where the thread is the `VirtualCore` and the framework's guard does not fire. See [the rule above](#the-rule).
- **`on(event::X&)` silently never fires.** Use `on(event::X&&)` or `on(event::X const&)` for everything except the `with_timeout` timer, which is delivered as an lvalue.
- **A bare `EVRUN_ONCE` can park for a very long time** under a timerfd-enabled libev build with no heap timers. Pump with `run_until`, `run_sync`, `run_for` (their park is capped by a heap timer) or `run(EVRUN_NOWAIT)`.
- **Every timed API takes `qb::duration` or another `std::chrono::duration`, never a bare number.** `setTimeout(500)` does not compile, and there is no `double`-seconds overload to fall back on — see [the time vocabulary](../0_foundations/time.md#qbduration-rejects-a-bare-integer).
- **One thread per listener.** Never share I/O objects, watchers or the loop across threads. If two threads must talk, the actor mailbox is the channel; for a call that must run off the loop, [`offload`](./coroutines.md#offloading-blocking-work) is.

## See also

- [C++20 coroutines](./coroutines.md) — the `co_await` model layered on this loop: awaiters, cancellation, combinators, channels, and the scheduler whose drain this page bounds.
- [Transports](./transports.md) — what happens between a readable fd and your `on(Protocol::message&&)`.
- [Protocols](./protocols.md) — the framing contract the read loop drives.
- [What has no coroutine form](./gaps.md) — accept, QUIC, signals and file I/O, and why.
- [The time vocabulary](../0_foundations/time.md) — `qb::duration`, `qb::mono_time`, `qb::wall_time`.
- [Async, lifecycle, and allocation invariants](../7_reference/io_invariants.md) — the same guarantees in reference form.
