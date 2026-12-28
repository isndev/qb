# C++20 coroutines

> **Audience:** Adopter · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported) — 90fa721f

`qb::io::async` ships a native C++20/23 coroutine layer — `task<T>`, awaiters, combinators, channels, structured-concurrency scopes, generators, streams, retry, and cancellation — running directly on the same single-threaded libev loop as the rest of `qb-io`, so asynchronous code reads as straight-line sequential code.

**Prerequisites:** [The async runtime](./async_system.md), [qb-io overview](./README.md) — **See also:** [What has no coroutine form](./gaps.md) · [Transports](./transports.md) · [Protocols](./protocols.md) · [Async, lifecycle, and allocation invariants](../7_reference/io_invariants.md)

## Summary

A coroutine in `qb-io` is any function that returns `qb::io::async::task<T>` and uses `co_await`, `co_return`, or (for generators) `co_yield`. Tasks suspend at `co_await` and hand control back to the thread's event loop; the loop resumes them when the awaited timer, socket, channel, lock, or inner task completes. Everything runs on one thread per scheduler, cooperatively — two coroutines on the same thread are never concurrent, which is what makes the synchronization primitives lock-free and the actor-integration rules tractable.

Include the whole layer with one header:

```cpp
#include <qb/io/async/coroutine.h>   // task, awaiters, scheduler, combinators, …
```

`<qb/io/async.h>` pulls it in transitively, so any program that already uses the async runtime has the coroutine API available. The TCP connect awaiter lives in `<qb/io/async/tcp/connector.h>` (guarded by `__cpp_impl_coroutine`) and is reached through `<qb/io/async.h>`.
<!-- src: qb/src/qb/io/async/coroutine.h, qb/src/qb/io/async.h:53 -->

The framework targets C++20 by default; coroutine support requires a compiler with working C++20 coroutines.
<!-- src: qb/README.md (C++20 requirement); connector.h gated on __cpp_impl_coroutine -->

Every timed coroutine API on this page takes a `qb::duration` (a `std::chrono::nanoseconds` span; any `std::chrono::duration` converts implicitly). Deadlines that need an absolute point use `std::chrono::steady_clock::time_point` (the type behind `qb::mono_time`). Raw `double`-seconds arguments are not part of this surface.
<!-- src: qb/src/qb/io/async/coroutine/awaiter.h:367, cancellation.h:1451-1452 -->

## The execution model

```mermaid
flowchart TB
    L["qb::io::async::listener<br/>one per thread · owns the libev loop"]
    L --> Sched["CoroutineScheduler<br/>one per listener · thread-local"]
    Sched --> A["spawn(task&lt;void&gt;&&)<br/>detached, fire-and-forget"]
    Sched --> B["spawn(Callable)<br/>closure-owning overload"]
    Sched --> C["schedule_resume(handle)<br/>wake a continuation after co_await"]
    Sched --> D["run_ready()<br/>drain the ready queue each loop tick"]
```

| Property | Value | Source |
|---|---|---|
| Schedulers per thread | one (`thread_local`, owned by the listener) | `scheduler.h:270-274`, `utils.h:216` |
| Concurrency model | cooperative, single-threaded | `scheduler.h:270-274` |
| Interleaving point | `co_await` only | `scheduler.h:1146-1157` (Factbook) |
| OS mutexes / atomics on the hot path | none, within one thread | `scheduler.h:49-58`, `sync.h:33-36` |
| Cross-thread wake-up | route through the `qb-core` actor mailbox; a call made on another thread: `offload` | `scheduler.h:275-278`; `offload.h:49-59` |

Because all coroutines on a thread share one scheduler and one event loop, only one runs at a time and another can start only at a suspension point. Mutual exclusion between two coroutines on the same thread is therefore a property of the model, not something you lock for. Pushing or resuming a coroutine from a *different* thread is undefined behavior — the scheduler holds no mutex; cross-thread signaling must go through the actor mailbox (see [Safe integration with `qb::Actor`](#safe-integration-with-qbactor)). The one crossing the layer makes for you is [`offload`](#offloading-blocking-work): the call runs on a pool thread, and the coroutine is resumed back on its own.
<!-- src: qb/src/qb/io/async/coroutine/scheduler.h:268-278 -->

## Quick start (standalone)

Outside `qb-core`, drive the loop yourself: initialize the thread's listener, then hand the root task to `run_sync`, which pumps the loop until that task completes and returns its value.

```cpp
// src: derived from examples/03-coroutines/01-first-coroutine.cpp
#include <qb/io/async/coroutine.h>
#include <chrono>
#include <iostream>

using namespace qb::io::async;
using namespace std::chrono_literals;

task<int> compute_value(int base) {
    co_await sleep(100ms);            // suspends; the loop runs other work
    co_return base * 2;
}

task<void> use_computed_value() {
    int result = co_await compute_value(21);
    std::cout << "Result: " << result << '\n';   // prints "Result: 42"
}

int main() {
    qb::io::async::init();                        // no-op, kept for symmetry (see below)
    run_sync(use_computed_value());               // pump the loop until the task is done
    return 0;
}
```

`init()` is a **no-op** kept for symmetry — its whole body is a comment. `listener::current` is a `thread_local` that initializes itself on first access, so nothing needs readying; and `init()` deliberately does *not* clear existing state, because fixtures that share a thread's listener would have their already-registered watchers invalidated. For a genuinely clean loop, call `listener::current.clear()` (see [The async runtime](./async_system.md#one-loop-one-thread-no-lock)). `coro_scheduler()` returns the listener's scheduler so `spawn`, timers, and `run_ready()` all share one loop; `run_sync` spawns onto it for you, which is why the example above never names it.

Prefer `run_sync(awaitable)` over `run_for(duration)` for a root task. `run_sync` returns when the work is done — it pumps the loop until the awaitable completes, then yields its value or rethrows its exception. `run_for` returns when the *duration* is up, so it burns its whole budget even when the work finished early, and the duration is a correctness guess in the other direction too: pick it too small on a loaded machine and the coroutine is abandoned mid-flight, with no diagnostic and exit code 0. Reach for `run_for` only when pumping the loop for a fixed span is genuinely what you mean. Under `qb-core`, each `VirtualCore` owns its listener and pumps the loop for you — you call neither from inside an actor (see [Safe integration with `qb::Actor`](#safe-integration-with-qbactor)).
<!-- src: qb/src/qb/io/async/listener.h:2470 (init), qb/src/qb/io/async/coroutine/utils.h:216 (coro_scheduler), :233 (run_for), :307 (run_sync), examples/03-coroutines/01-first-coroutine.cpp:144-175 -->

## `task<T>` — the coroutine return type

`task<T>` (`coroutine/task.h`) is the primary return type. `T` is the value produced by `co_return`; use `task<void>` when there is none.

```cpp
// src: derived from qb/src/qb/io/async/coroutine/task.h
#include <qb/io/async/coroutine.h>
using namespace qb::io::async;
using namespace std::chrono_literals;

task<int> async_add(int a, int b) {
    co_await sleep(0ms);             // yield once, then resume on the same thread
    co_return a + b;
}

task<void> caller() {
    int v = co_await async_add(3, 4);   // suspends caller until async_add finishes
    // v == 7
}
```

| Property | Detail | Source |
|---|---|---|
| Return types | `task<void>` or `task<T>` for any move-constructible `T` | `task.h:586`, `:1019` |
| `co_return` operand | `return_value` takes it as a by-value `T` parameter does; on MSVC, for a `T` aligned past 64 (which it refuses to pass by value, C2719), by a `T const &` and a `T &&` overload (3.4) | `task.h:751`, `:762`, `:774` |
| Initial suspend | `std::suspend_always` — lazy until spawned or awaited | `task.h:658-659` |
| Move-only | yes; a moved-from task is empty and destroys nothing | `task.h:870-871`, `:892-893` |
| Exception propagation | stored in the promise, re-thrown at the awaiting `co_await` | `task.h:736`, `:951-952` |
| Symmetric transfer | `await_suspend` returns a `coroutine_handle<>` — flat stack in deep chains | `task.h:919-920` |
| Frame allocation | thread-local size-bucketed freelist (`detail::CoroutineFrameAllocator`) | `task.h:240` |

`await_resume()` always checks for a stored exception first and re-throws it; if the task is somehow not ready it throws `std::logic_error` rather than returning an uninitialized value. You generally never see these paths — you `co_await` the task and the result (or exception) is delivered.
<!-- src: qb/src/qb/io/async/coroutine/task.h:943-961 -->

> `task<T>` is move-only. Pass it to `spawn` (or any consumer) with `std::move`. `coro_scheduler().spawn(t)` is a compile error; write `coro_scheduler().spawn(std::move(t))`. See the [`spawn(Callable)` overload](#the-scheduler) for the case where you want to hand a lambda directly.
<!-- src: qb/src/qb/io/async/coroutine/task.h:892-893; scheduler.h:833 (Factbook) -->

### `shared_task<T>` — one computation, many awaiters

`shared_task<T>` (`coroutine/shared_task.h`) is a copyable handle to a single coroutine result. `make_shared_task` immediately schedules a runner on the current coroutine scheduler; execution begins when that ready queue is drained, even if nobody awaits the handle. Any number of later awaits observe the same result without re-running it. Keep a plain `task<T>` when work must remain lazy until it is awaited.

```cpp
// src: derived from qb/src/qb/io/async/coroutine/shared_task.h
#include <qb/io/async/coroutine.h>
using namespace qb::io::async;
using namespace std::chrono_literals;

task<int> compute_value() { co_await sleep(50ms); co_return 42; }

task<void> fan_out() {
    shared_task<int> shared = make_shared_task(compute_value());
    int a = co_await shared;        // observes the scheduled computation
    int b = co_await shared;        // reuses the cached result, no extra work
    // a == b == 42
}
```

Awaiting a default-constructed `shared_task` throws `std::logic_error` — construct it through `make_shared_task`.
<!-- src: qb/src/qb/io/async/coroutine/shared_task.h:208, :412 -->

## The scheduler

The per-thread scheduler is reached through `coro_scheduler()` (`coroutine/utils.h`), which returns the listener's `CoroutineScheduler` (`coroutine/scheduler.h`).

```cpp
// Detached, fire-and-forget — the scheduler owns the frame to completion.
coro_scheduler().spawn(std::move(my_task));

// Closure-owning overload: pass the lambda itself (no trailing ()),
// so the closure is moved into an owning frame and cannot dangle.
coro_scheduler().spawn([captured]() -> task<void> {
    co_await do_work(captured);
});

// Introspection
std::size_t live    = coro_scheduler().active_count();   // ready + suspended
std::size_t pending = coro_scheduler().pending_count();  // ready queue only
bool        ready   = coro_scheduler().has_ready();
```
<!-- src: qb/src/qb/io/async/coroutine/scheduler.h:833 (spawn task), :984 (spawn Callable), :1319 (active_count), :1263 (pending_count), :1229 (has_ready); utils.h:216 (coro_scheduler) -->

`spawn(task<void>&&)` takes ownership of the handle: the coroutine runs to completion even after the original `task` object is destroyed, and the scheduler frees the frame when it finishes. `spawn(Callable)` accepts a no-argument callable returning `task<void>` and moves the closure into an owning wrapper frame — the fix for the "dangling lambda" trap described in [Lifetime footguns](#lifetime-footguns). `schedule_resume()` does *not* take ownership; it is how awaiters wake a continuation whose frame belongs to a `task<T>` object elsewhere.
<!-- src: qb/src/qb/io/async/coroutine/scheduler.h:811-833 (spawn task), :951-987 (spawn Callable), :1051 (schedule_resume, Factbook) -->

`active_count()` returns ready-queue frames plus suspended frames — the count of coroutines still in flight, which is what a drain or shutdown loop needs. Note what it does *not* count: a spawned coroutine parked on an inner `task` is tracked only in `owned_frames_`, because only the innermost I/O or timer awaiter registers as suspended (`src/qb/io/async/coroutine/scheduler.h:1364-1375`).

### Where an allocation can fail

Creating a `task` or `async_generator` can throw `std::bad_alloc` before its body starts. When the allocator takes another system block, it also makes room for a wake on each scheduler on that thread. Reusing a pooled block reuses its place. Constructing another scheduler can throw while it makes room for existing frames.

For a coroutine with your own promise type, the first suspension on a qb awaiter that can queue it takes a place for the life of that wait. Catch `std::bad_alloc` around the `co_await`. Registering a wait can also throw there, before the watcher starts. You may destroy such a coroutine at any moment of the wait: if its wake is already queued, the awaiter takes it back (3.4; before, the loop resumed the freed frame). A failed `spawn(std::move(t))` leaves the task with its caller. The end of a coroutine asks for nothing: a completed frame waits for the drain that frees it in a list linked through the frames themselves.

`spawn()` of a callable calls it in the call (since 3.4, Huly QB-1306), and its coroutine starts in the loop, in the order of the spawns, as it always did. So the frame of a coroutine lambda is asked for while you can still answer: `spawn()` throws `std::bad_alloc`, and has then started nothing — no count, no name, no child in the scope. It throws nothing else of its own; what moving your callable into the coroutine throws comes out of it too. Any other exception the callable lets out before it returns its task belongs to its coroutine, as if the body had thrown: the log for a coroutine that belongs to nobody, `join_all()` for a scope. The same rule holds at every door: `CoroutineScheduler::spawn`, `coroutine_scope::spawn`, `Actor::spawn` and `Actor::spawn_detached`, named or not.

```cpp
try {
    spawn([url = _url](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> { co_await refresh(ctx, url); });
} catch (std::bad_alloc const &) {
    _refresh_due = true; // nothing was started: ask again later
}
```

A wait that starts in several steps undoes them when one is refused (since 3.4, Huly QB-1306). `when_all`, `when_any`, `coro_with_timeout` and `make_cancellable` start branches; `select` registers on each channel; a timed wait arms a watchdog; the waits of a channel, of a mutex or another primitive of `sync.h` and of a `shared_task` join a list. Refused at one of these steps, the `co_await` throws `std::bad_alloc`, no branch has run, nothing wakes the coroutine later, and an awaiter you kept in a local can be awaited again. `recv_for()` and `send_for()` return a `task`: it has ended with the exception, so make the call again.

Once admitted, a wake survives a refused queue or address-table allocation. A second wake keeps the same place. Passing an arbitrary handle directly to the scheduler without a qb allocation or wait gives it no chance to reserve space in advance. Neither does a task made on one thread and spawned on another: its place is on the thread that made it.

On a 64-bit build the reserve costs **32 bytes per place per scheduler** before rounding. A ring slot takes 16 bytes and two address slots take 16 more. Each buffer doubles independently, starting at 64 ring slots and 32 addresses. The bound includes cached blocks. Each spare stays untouched until needed. At the next reservation check the scheduler frees a spare if its active buffer already covers the bound.

### Never pump the loop from inside a coroutine

Calling `run`, `run_once`, `run_until`, `run_for` or `run_sync` from **inside a coroutine body** throws `std::logic_error` (and asserts in debug). A coroutine body is resumed *by* `CoroutineScheduler::run_ready()`, so the `in_run_ready_` flag is set, and `ensure_not_inside_ready_drain()` sees it (`src/qb/io/async/coroutine/scheduler.h:1254`; `src/qb/io/async/listener.h:2490`). A second, deeper guard inside `run_ready()` itself makes a nested drain a no-op: it resumes nothing and returns `0`, leaving the coroutines to the enclosing drain — which is what lets a library drain such as `Redis::await()` run `listener::current.run()` from a coroutine body. Until 3.3 that guard asserted in debug (Huly QB-253; `src/qb/io/async/coroutine/scheduler.h:1130-1132`). Both guards read the drain, and only the drain: a coroutine that qb-core resumes inline — an actor's `onInit()` before its first suspension, the continuation of an `ask` — is not under one, so a blocking pump called there does not throw, and the passes it makes are ordinary passes: they resume the other ready coroutines, the one it waits for among them. Making such a pass resume nothing, as a pass nested in a drain does, was built and measured for 3.4, then withdrawn: `run_sync()` in an `onInit()` would have waited for ever on the coroutine it could no longer resume (Huly QB-1246). The pump still blocks its core while it runs, which the next paragraph is about.

**That guard does not fire in an actor event handler**, which is where the mistake is actually made — an actor handler runs *after* `listener::run()` has returned, so nothing is draining. The consequence is a silently frozen `VirtualCore`, and [the async runtime page owns the full rule](./async_system.md#run_sync-and-run_for-block-the-calling-thread). Inside an actor, `Actor::spawn` and `co_await` are the only correct spelling.
<!-- src: qb/src/qb/io/async/coroutine/scheduler.h:1319 (active_count), :1128-1132 (re-entrancy guard), :1254 (is_draining_ready); qb/src/qb/io/async/listener.h:2490 (ensure_not_inside_ready_drain) -->

## Awaiters

Awaiters bridge coroutines to libev events. The free functions in `coroutine/utils.h` cover the common cases; `coroutine/awaiter.h` defines the underlying types (`timer_awaiter`, `socket_awaiter`, `async_awaiter<T>`).

```cpp
// src: derived from qb/src/qb/io/async/coroutine/utils.h, awaiter.h
#include <qb/io/async/coroutine.h>
using namespace qb::io::async;
using namespace std::chrono_literals;

co_await sleep(500ms);              // suspend for a duration (qb::duration)

co_await wait_readable(fd);         // resume when fd is EV_READ ready
co_await wait_writable(fd);         // resume when fd is EV_WRITE ready
auto wait = wait_for_io(fd, EV_READ | EV_WRITE);
co_await wait;                      // resume on either one: wait.revents_ says which
```

Note what `wait_readable` takes: a **raw descriptor**. A descriptor the loop gives up ends the wait too, with `EV_ERROR` in `revents_`: the next call on the descriptor says why. A closed one is a fault of the program, on which a build with assertions stops. It is the coroutine layer's only entry into the network stack, and it is one level below sessions and protocols — see [what has no coroutine form](./gaps.md) for the list of things that therefore have no awaiter.

### Bridging a callback API

`async_awaiter<T>` is the generic adapter, and it is the shape every callback-based library gets wrapped in — including the three qbm modules' own hand-rolled awaiters.

```cpp
// src: derived from qb/src/qb/io/async/coroutine/awaiter.h:696-706
// Bridge a callback-style API into a coroutine result.
int result = co_await async_awaiter<int>([](auto cb) {
    legacy_async_op([cb](int r) { cb(r); });   // cb fires from an event handler
});
```

The callback must fire **exactly once**: `await_resume` asserts on a resume with no result, because the only path that schedules the frame is the callback itself, which engages the result before waking it (`awaiter.h:800-804`). The awaiter holds a `shared_ptr<bool>` liveness flag that its destructor clears, so a callback that fires after the coroutine frame is gone is a safe no-op rather than a use-after-free (`awaiter.h:763-771`, `:808-814`).

What it does **not** give you is cancellation-awareness. A coroutine parked in an `async_awaiter` registers no `on_cancel` hook, so `cancel()` neither wakes it nor unwinds it; it stays parked until the operation completes naturally. To make one interruptible inside an actor, wrap it — `ctx.cancellable(...)`, `with_deadline(...)`, or a `when_any` against `check_cancelled(tok)`.

`sleep(qb::duration)` with a duration of zero or less is a **cooperative yield**, not a kernel timer: the coroutine is re-enqueued at the back of the ready queue and resumes on the next scheduler turn. A positive duration arms an `ev_timer`. There is no `sleep_until` in this layer; for an absolute deadline use [`with_deadline`](#cancellation).
<!-- src: qb/src/qb/io/async/coroutine/awaiter.h:342-351 (yield_only_ rationale), :369 (duration <= 0), :388-394 (re-enqueue, no timer), utils.h:101 (sleep); no sleep_until exists -->

> Awaiters must remain alive until `await_resume()`. Never create a temporary awaiter that goes out of scope before the coroutine resumes. The framework awaiters stop their libev watcher in `await_resume()` and in their destructor, so an early return or thrown exception cannot leave a live watcher pointing at a freed frame.
<!-- src: qb/src/qb/io/async/coroutine/awaiter.h:30-35, :428-443 (await_resume stops the watcher), :453-477 (destructor) -->

> Nor is one copied. Since 3.3 the connect awaiters, `select`'s and `when_all` / `when_any`'s are neither copyable nor movable, as `timeout_awaiter` and `awaiter_base` already were: each destructor deactivates, resolves or reclaims through a state a copy shared, so the copy destroyed first -- a temporary, a vector's old storage -- left the live awaiter never resuming (Huly QB-302). So is every other awaiter of qb whose destructor undoes what it registered -- a channel's send and receive, the eight of `sync.h`, the cancellation ones, `coroutine_scope`'s joins, `shared_task`'s, `async_generator::next()`'s, the quorum's: a copy destroyed first retracted the live wait or gave a permit or a lock back twice (Huly QB-1000). `co_await` what the factory returns, or name it once (`auto op = tcp::connect(u, 5s); co_await op;`) and `co_await` the name. `scripts/check-awaiter-copy.py` holds every awaiter of qb and of the modules to that rule.
<!-- src: qb/src/qb/io/async/tcp/connector.h:1369-1372, qb/src/qb/io/async/coroutine/combinators.h:196-199, qb/src/qb/io/async/coroutine/channel.h:1885-1888; qb/src/qb/io/async/coroutine/channel.h:332-335, qb/src/qb/io/async/coroutine/sync.h:125-128 (copy and move deleted) -->

### Awaiting a TCP connect

The coroutine connect factory (`tcp/connector.h`) returns an awaiter that yields `std::optional<Socket_>` — empty on timeout or error.

```cpp
// src: derived from qb/src/qb/io/async/tcp/connector.h
#include <qb/io/async.h>            // pulls in tcp/connector.h
using namespace qb::io::async;
using namespace std::chrono_literals;

task<void> connect_to(qb::io::uri remote) {
    auto op   = tcp::connect(remote, 5s);   // named, it says why a connect failed
    auto sock = co_await op;                // std::optional<...>: empty on every failure
    if (!sock) {
        // timed out or failed to connect: op.error() says which, op.message() OpenSSL's reason (3.4)
        co_return;
    }
    // use *sock
}
```

`connect<Transport>(uri remote, qb::duration timeout = qb::duration::zero(), bool verify_peer = true)` defaults to `transport::tcp`. A zero timeout means no deadline.
<!-- src: qb/src/qb/io/async/tcp/connector.h:1461-1465 (connect factory), :1417-1418 (await_resume std::optional<Socket_>) -->

A connect that failed resumes with an empty optional, and since 3.4 its awaiter says why. `error()` is what the socket recorded for a TLS handshake that failed, the resolver's answer for a name with no address, else the system's error of the attempt that ended the run -- a refusal, ETIMEDOUT, ECONNRESET --, and it is empty when the connect succeeded or before it was awaited. `message()` is OpenSSL's reason for that error, or on POSIX the resolver's sentence, and empty for a system code: `error().message()` reads one on every platform. Both are read on a named awaiter (`auto op = connect<transport::stcp>(remote, 5s); auto socket = co_await op;`). A connect the system refuses memory for ends too (since 3.4): `std::bad_alloc` leaves the `co_await` when its start is refused, and once it is under way the coroutine resumes empty, `error()` being the failure the connect met or, where the memory is what ended it, `ENOMEM` (`WSAENOBUFS` on Windows). A callback `connect()` does the same: it throws, or its callback is called, once.
<!-- src: qb/src/qb/io/async/tcp/connector.h:1433-1443 (error), :1445-1450 (message) -->

**Every address, in order (3.3).** A hostname URI resolves to every address of its family -- IPv4 unless the URI says otherwise -- and the connector tries them in the resolver's order. One that refuses, fails or does not answer within its share of the deadline is closed and the next is tried; the deadline stays the whole connect's, and a TLS failure on an address that answered is final: the next would present the same server (`src/qb/io/async/tcp/connector.h:163-169`). The share is `tcp::connect_attempt_budget`: the time left over the addresses left, never under two seconds unless less is left, so a dead first address in a DNS round-robin no longer eats the deadline (`src/qb/io/tcp/socket.cpp:141-148`). `connect<Transport>(std::vector<qb::io::endpoint> endpoints, std::string host, timeout, verify_peer)` runs the same over addresses you resolved yourself -- on the [offload pool](#offloading-blocking-work), from a cache -- with `host` the name TLS verifies (`src/qb/io/async/tcp/connector.h:1486`).

## Offloading blocking work

A coroutine suspends only at `co_await`. A call that **blocks** — a read of a cold file, `getaddrinfo`, a key derivation sized for a login endpoint, the compression of a large payload — suspends nothing: it holds the loop thread, and every other coroutine, timer and socket of that thread waits with it ([what has no coroutine form](./gaps.md) names the usual ones). Since 3.3, `co_await offload(fn, args...)` moves such a call to a small pool and suspends the coroutine until it has returned:

```cpp
// src: derived from examples/03-coroutines/15-offloading-blocking-work.cpp
#include <qb/io/async.h>
#include <thread>
using namespace qb::io::async;
using namespace std::chrono_literals;

int blocking_call(int x) {                        // stands for any call that blocks its thread
    std::this_thread::sleep_for(300ms);
    return x * 2;
}

task<int> handler() {
    int r = co_await offload(blocking_call, 21);  // a pool thread blocks; this loop keeps turning
    co_return r;                                  // resumed on this loop, with 42
}
```

The example measures it beside a 5 ms heartbeat: called inline, the 300 ms call is the heartbeat's worst gap; offloaded, the worst gap stays one tick.

The contract of `offload` is four rules (`qb/src/qb/io/async/coroutine/offload.h:24-40`):

1. **Values in, values out.** The callable and its arguments are copied at the call, like `std::thread`'s; the pool invokes `std::invoke(std::move(fn), std::move(args)...)` and destroys them there, right after the call (`run()`, `qb/src/qb/io/async/coroutine/offload.h:202-213`). The result is a value — a callable returning a reference does not compile — handed back by `co_await`.
2. **The callable runs on another thread.** It must not touch an actor, a qb-io object, a coroutine or anything the awaiting loop owns. Inside it, `listener::current` is the *pool* thread's listener, not the awaiting loop's.
3. **The coroutine resumes on the thread that awaited**, in a turn of its loop, never on a pool thread. An exception the callable throws is rethrown by `co_await`.
4. **A running call cannot be interrupted.** If the waiting frame is destroyed while it runs — a `when_any` loser, a cancelled scope — the call goes to its end, its result is destroyed on the awaiting loop, `offload_stats::discarded` counts it, and nothing is resumed (`~offload_awaiter`, `qb/src/qb/io/async/coroutine/offload.h:284-291`).

The pool is one per process and starts with the first `offload` — no thread exists before it. It runs two threads unless `set_offload_threads(n)` said otherwise first (the call answers `false` once the pool has started, or when there is no memory to make it), serves an unbounded FIFO queue, and is stopped at process exit: a queued call is dropped, a running one finishes, so an offload still running then delays the exit. `current_offload_stats()` reads its counters — `threads`, `submitted`, `completed`, `discarded`, `queued` — without starting it (`qb/src/qb/io/async/coroutine/offload.h:107-130`).

How the resume crosses threads, and what that costs a loop that never offloads: each thread that awaits an offload gets a completion port, its own `ev_async` watcher on that thread's loop, started while an offload of the thread is in flight and stopped once none is (`qb/src/qb/io/async/offload.cpp:47-49`). A pool thread hands the finished call back in `complete()`, under the port's mutex, so it never sends to a loop that is being destroyed (`qb/src/qb/io/async/offload.cpp:87-106`); the watcher's callback, `on_complete`, schedules the coroutine on the loop's own scheduler (`qb/src/qb/io/async/offload.cpp:289-308`). While started, the watcher is a referenced active watcher: the loop counts as busy (`has_work()`), a `VirtualCore` keeps pumping it and parks *inside* it, where the pool's send ends the park, and a blocking `async::run()` returns only once the offload has completed — as it would for a pending timer. A thread that never calls `offload` has no port, no watcher and no pipe, and no existing path of the loop changed to make room for one.

Inside an actor, write `ctx.offload(fn, args...)` (`ScopedCoroContext::offload`, `qb/src/qb/core/Actor.h:2476`): the same call, scoped to the actor, so a kill wakes the wait at once with `cancelled_error` rather than leaving the coroutine parked until the call returns — see [Safe integration with `qb::Actor`](#safe-integration-with-qbactor).
<!-- src: qb/src/qb/io/async/coroutine/offload.h:313 (offload), :124 (set_offload_threads), :130 (current_offload_stats); qb/src/qb/io/async/offload.cpp:73-76 (begin), :87-106 (complete), :289-308 (on_complete) -->

## Combinators

`coroutine/combinators.h` composes several tasks into one awaitable.

### `when_all` — wait for every task

```cpp
// Heterogeneous: returns std::tuple<A, B>
auto [a, b] = co_await when_all(fetch_int(), fetch_string());

// Homogeneous vector: returns std::vector<T>
std::vector<task<int>> work;
for (int i = 0; i < 8; ++i) work.push_back(compute(i));
std::vector<int> results = co_await when_all(std::move(work));
```
<!-- src: qb/src/qb/io/async/coroutine/combinators.h:242 (variadic), :369 (vector) -->

### `when_any` / `race` — first to finish wins

```cpp
// when_any returns when_any_result { size_t index; std::any value; std::exception_ptr exception; }
auto r = co_await when_any(fast(), slow(), backup());
// Structured bindings expose (index, value); the value is std::any:
auto [idx, value] = r;
int v = std::any_cast<int>(value);

// race(...) is a semantic alias for when_any(...).
co_await race(network_task(), local_cache_task());
```

`when_any_result::get<T>()` casts the winning value (and re-throws if the winner threw). On win, the losing branches are **reclaimed (cancelled)** — the scheduler tears down each loser, stopping its timers and dropping its result — so nothing lingers in the background.
<!-- src: qb/src/qb/io/async/coroutine/combinators.h:381 (when_any_result), :635 (when_any), :1171 (race) -->

### `coro_with_timeout` — deadline wrapper

```cpp
try {
    auto value = co_await coro_with_timeout(fetch_data(), 2s);   // returns T
    use(value);
} catch (const qb::io::async::timeout_error&) {
    // deadline elapsed before fetch_data() completed
}
```

`coro_with_timeout(task<T>&&, qb::duration)` returns `T` and **throws `timeout_error`** on timeout — it does not return an `std::optional`. On timeout the inner task keeps running in the background until it finishes naturally; its result is then dropped.

The awaiter arms a **raw self-stopping `ev_timer`** rather than spawning a `co_await sleep()` helper, deliberately: a spawned helper would leave one parked frame plus one armed watcher per in-flight call for the full timeout duration — the `ev_timer` lives in the awaiter's shared state instead (`combinators.h:794-826`). It is non-copyable and non-movable for the same reason — the watcher's `data` pointer refers to the state it owns.

Note the asymmetry between the timeout path and the teardown path, because it is easy to read as a contradiction. A **timeout** resolves the race in `resolve_timeout()` and leaves the inner task alone (`combinators.h:841-846`). A **destroyed awaiter** — this call was itself a `when_any` loser, or its scope was cancelled — tears the inner task down: it destroys the spawned runner, `forget`s the inner frame and drops it (`combinators.h:909-930`). For a genuinely interruptible deadline, use `with_deadline(op, tp, token)` instead.
<!-- src: qb/src/qb/io/async/coroutine/combinators.h:989 (coro_with_timeout returns T), :962 (throws timeout_error), :914-916 (inner task is not interrupted) -->

## Cancellation

`coroutine/cancellation.h` provides a cooperative `cancellation_token` and helpers that observe it.

```cpp
// src: derived from qb/src/qb/io/async/coroutine/cancellation.h
#include <qb/io/async/coroutine.h>
using namespace qb::io::async;
using namespace std::chrono_literals;

cancellation_token token;

// Sleep that wakes immediately with cancelled_error when the token fires.
task<void> worker(cancellation_token tok) {
    co_await cancellable_sleep(500ms, tok);
    // reached only if not cancelled before the timeout
}

// Run an operation against an absolute deadline.
task<int> bounded(task<int> op, cancellation_token tok) {
    auto deadline = std::chrono::steady_clock::now() + 200ms;
    co_return co_await with_deadline(std::move(op), deadline, tok);
}

token.on_cancel([] { release_resource(); });   // cleanup callback
token.cancel();                                 // same thread only
```

`cancellation_token` is copyable (copies share one intrusively refcounted `state`; the count is NOT atomic, because every copy lives on the owning thread — a copy is one register increment, which is what lets `qb::ask` take its context by value) and holds no mutex: `cancel()`, `on_cancel()` and `link()` must run on the token's own thread. `with_deadline(task<T>&& operation, std::chrono::steady_clock::time_point deadline, cancellation_token token = cancellation_token{null_token})` -- without a token, the empty one, which allocates nothing -- takes ownership of the moved operation at the call, so the returned task can be stored or passed on before it is awaited. It checks the absolute deadline on resume, then throws `timeout_error` if already past or `cancelled_error` on cancellation; a winning operation result is authoritative and is never reclassified against the clock afterwards. A wrapper coroutine of your own must also take a task operand by value, as `bounded` does above. `co_await check_cancelled(token)` waits for cancellation, then throws `cancelled_error`. `co_await yield_or_cancel(token)` yields and checks on resume. It throws only if cancelled. `make_cancellable(task, token)` wraps a task so it surfaces cancellation.
Its `task_runner` constructs a successful value with `result.emplace`, so a movable result does not have to be assignable (`src/qb/io/async/coroutine/cancellation.h:970-974`).
<!-- src: qb/src/qb/io/async/coroutine/cancellation.h:513 (cancel), :543 (on_cancel), :1451-1453 (with_deadline owns its operation), :1393 (owning frame), :1402-1404 (deadline already past), :768 (check_cancelled), :814 (yield_or_cancel), :1144 (make_cancellable), :1251 (cancellable_sleep) -->

A token from `ScopedCoroContext::child_token()` follows its parent scope but can be cancelled independently (`src/qb/core/Actor.h:2400-2404`).
The private `child_state` unlinks from its parent when cancelled or destroyed (`src/qb/io/async/coroutine/cancellation.h:287-304,399-400`).
Public `cancel_hook` callbacks run before propagation to linked children (`src/qb/io/async/coroutine/cancellation.h:417-431`).
`linked_child_token` retains and rechecks the parent state before installing that link (`src/qb/io/async/coroutine/cancellation.h:646-667`).

> **Cross-thread cancellation.** A token has no lock. To cancel from another thread, send a `qb-core` actor event to the owning thread and call `token.cancel()` from that actor's synchronous handler, where it runs on the right thread.
<!-- src: qb/src/qb/io/async/coroutine/cancellation.h:247-248 -->

## Every awaitable, and what cancellation does to it

This is the table to read before you rely on cancellation for anything. **`cancel()` does not stop a coroutine.** It sets a flag and runs the callbacks registered against that token — and only five awaitables in the whole layer register one. A coroutine parked on anything else is listening to nothing: it stays parked until its own operation completes naturally, and then resumes into a world that may have moved on.

The distinction the vocabulary draws, and which the rest of this section depends on: **cancellation-aware** means the awaiter registers on the token — an embedded `cancel_hook` through `link()` (zero allocation, O(1) to link and to unlink; what every awaiter below and `qb::ask` use), or an `on_cancel` callback (a `std::function` the token stores, O(1) to register and to remove whatever the number registered) — so `cancel()` wakes it. `cancel()` fires the hooks first, in no promised order among them, then the `on_cancel` callbacks in the order of their slots: a registration takes the slot a removal freed before a new one, so after removals a callback may run before one registered earlier. A callable stays in the slot it was registered in until it is destroyed there, and runs there. **Cancellable** means you can *wrap* it so that something else wakes on your behalf — which is what `make_cancellable`, `with_deadline` and `when_any` are for. Everything can be made cancellable; almost nothing is cancellation-aware.

### Cancellation-aware — `cancel()` wakes these

| Awaitable | Parks on | Hook | On cancel |
|---|---|---|---|
| `co_await cancellable_sleep(d, tok)` | its own timer, in its frame, as `sleep(d)` does | `link()` — `cancellation.h:1195` | stops the timer and wakes now; the `co_await` throws `cancelled_error` |
| `co_await make_cancellable(std::move(t), tok, throw_on_cancel)` | a spawned `task_runner` driving the inner task | `link()` — `cancellation.h:914` (`:1067` for `void`) | destroys the runner frame **first**, then `forget`s and drops the inner task, then resumes the waiter; throws `cancelled_error` when `throw_on_cancel` |
| `co_await with_deadline(std::move(op), deadline, tok)` | `when_any(op, timeout_branch)`; the timeout branch owns the hook | `link()` — `cancellation.h:1322` | resolves the branch with `result == 1`, reclaims the deadline timer, and `with_deadline` throws `cancelled_error` |
| `co_await check_cancelled(tok)` | nothing but the token itself | `link()` — `cancellation.h:734` | resumes and throws `cancelled_error` |
| `co_await sem.acquire(tok)` | the semaphore's `_waiters` deque | `link()` — `sync.h:249` | marks the node cancelled, retracts it from the queue, resumes, and throws `cancelled_error` |

`yield_or_cancel(tok)` returns the coroutine to the ready queue and checks the token on resume (`cancellation.h:779-816`). It registers no cancellation hook. Other ready coroutines can run, but a queued `KillEvent` waits for the core to read its mailbox. The scheduler can resume coroutines 65 536 times in one turn. Between compute steps, use `co_await ctx.sleep(d)` with a positive delay to let the core handle events.

### Not cancellation-aware — `cancel()` does nothing to these

Everything else. Grouped by what they park on, because that determines what *does* eventually wake them.

| Awaitable | Parks on | Woken by |
|---|---|---|
| `co_await sleep(d)` | `timer_awaiter`, i.e. a `ev_timer` (`awaiter.h:329`); `d <= 0` is a bare re-enqueue with no timer at all | the timer |
| `co_await wait_readable(fd)` / `wait_writable(fd)` / `wait_for_io(fd, ev)` | `socket_awaiter`, i.e. a `ev_io` watcher (`awaiter.h:539`) | fd readiness |
| `co_await async_awaiter<T>(op)` | your callback (`awaiter.h:713`) | your callback |
| `co_await tcp::connect(uri, timeout)` | the callback connector (`async/tcp/connector.h:1327`) | connect success, failure, or the connector's own deadline |
| `co_await offload(fn, args...)` | the thread's offload port: an `ev_async` the pool sends (`offload.h:49-59`) | the call returning on a pool thread — a running call is never interrupted |
| `co_await innerTask` | the inner coroutine, by **symmetric transfer** (`task.h:920`) | the inner coroutine finishing |
| `co_await sharedTask` | the shared state's waiter list (`shared_task.h:154`) | the one computation finishing |
| `co_await when_all(...)` / `when_any(...)` / `race(...)` | N spawned branch runners (`combinators.h:99`, `:469`) | the branches |
| `co_await coro_with_timeout(t, d)` | a spawned runner **and** a raw self-stopping `ev_timer` (`combinators.h:826`) | whichever comes first |
| `co_await ch.send(v)` / `ch.recv()` | the channel's own list of senders (an intrusive node in the awaiter) / the channel's own list of receivers (each awaiter its own node) — `send_awaiter` (`channel.h:309`), `recv_awaiter` (`:413`) | a counterparty, or `close()` |
| `co_await ch.send_for(v, d)` / `ch.recv_for(d)` | the channel's list of senders or of select registrations (a node the awaiter embeds), plus a watchdog `ev_timer` the awaiter owns and stops as the wait ends, the frame in the scheduler's suspended set while it is armed, as a `sleep()`'s is (Huly QB-273) — `timed_recv_awaiter` (`channel.h:803`), `timed_send_awaiter` (`:1020`) | a counterparty, `close()`, or its watchdog |
| `co_await select(a, b, ...)` | every channel's list of select registrations (one node per channel in the awaiter), through `channel_select_awaiter` (`channel.h:1786`) | the first channel with data or a close |
| `co_await sem.acquire()` (no token) / `mtx.lock()` / `rw.lock_read()` / `lock_write()` — only when the permit or lock is NOT free: a free one is taken without suspending | the primitive's own waiter deque — `acquire_awaiter` (`sync.h:102`), `lock_awaiter` (`:473`), `read_lock_awaiter` (`:717`), `write_lock_awaiter` (`:775`) | a `release()` / `unlock()`, which hands the permit or lock over (FIFO) before resuming the waiter |
| `co_await b.arrive_and_wait()` / `ev.wait()` / `latch.wait()` | the primitive's waiter list — `arrive_awaiter` (`sync.h:1049`) and the two `wait_awaiter`s (`:1213`, `:1419`) | the final arrival / `set()` / the count reaching zero |
| `co_await gen.next()` (async generator) | the generator, by symmetric transfer (`generator.h:513`) | the generator's next `co_yield` |
| `co_await stream.collect()` and every other terminal | an ordinary `task` over the source | the source |
| `co_await with_retry(f, policy)` | `f()`, and `sleep(delay)` between attempts (`retry.h:273`, `:321`, `:379`) | `f()` or the backoff timer — **the backoff is a plain `sleep`, not `cancellable_sleep`** |

Two entries deserve a sentence of their own. **`coro_with_timeout` does not interrupt anything on timeout**: the timeout path sets the result and resumes the waiter, never touching the inner task, which runs to completion in the background and has its result dropped. And **`with_retry` parked in its backoff cannot be woken by a token** — `retry.h` does not include `cancellation.h` at all, so a 30-second `max_delay` is 30 seconds.

### The other way a parked coroutine ends: its frame is destroyed

Since almost nothing is cancellation-aware, the mechanism that actually reclaims a parked coroutine in this framework is **structural**: someone destroys the frame, and the awaiter's destructor cleans up on the way out. That is what `coroutine_scope`'s cancel policy and `when_any`'s loser reclaim do, and what `Actor::kill()` does through the context's cancellation-aware operations — `ctx.cancellable(t)` and `ctx.offload(...)` destroy the inner frame they wrapped. The kill destroys no frame by itself: a spawned coroutine parked on anything else is neither woken nor reclaimed by it (see [below](#safe-integration-with-qbactor)).

Every awaiter in the layer therefore carries a destructor that has to survive "destroyed while still parked", and they are worth knowing as a family because the pattern is the same each time:

- **Watcher-backed awaiters stop the watcher unconditionally, gated only on "was it armed", never on `ev_is_active`.** A one-shot `ev_timer` is auto-stopped by libev the instant it expires — *before* its callback runs — so between expiry and dispatch it is inactive yet still sitting in `pendings[]` with `w->data` pointing at the awaiter. An active-gated stop would skip it and leave a freed watcher queued for invocation (`awaiter.h:459-478`).
- **They scrub the scheduler's queues, not just the suspended set.** Once a watcher has fired, the frame has already moved out of `suspended_coroutines_` and *into* the ready queue and in-flight set. `unregister_suspended()` alone would leave a dangling handle for the next drain to resume; `unschedule()` → `forget_frame_from()` → `CoroutineScheduler::forget()` normally takes the frame out of all three in amortized O(1) — out of the suspended and in-flight sets at once, while its ready-queue entry stays in place, counted as forgotten, and the drain skips it unread (the first entries popped at a counted address are the dead ones, so a later frame built there keeps its own place); the drain that reaches it makes one probe of that count a pop until the last forgotten entry is popped, at most one probe an entry of that drain (`awaiter.h:299-303`; `scheduler.h:939`), on the scheduler the awaiter registered with while that one lives, else on the current one — the cached pointer, which a reset may have left dangling, is compared against the thread's live schedulers before it is followed (Huly QB-1220). If the count table cannot grow, `forget()` scans backwards and clears the last entry at that address. If ring growth is refused, the scheduler removes cleared and counted entries in order before using the reserve.
- **Every primitive wait leaves the ready queue as it ends.** A timer or socket, a channel send, receive or select (including timed operations), a semaphore, a lock, a barrier, a latch, either kind of event and a cancellation-token wait all follow the same rule. It includes the turns taken by `sleep(0)` and `yield_or_cancel()`. A wake queues the coroutine for the drain. If you drive a task by hand and resume that same handle first, `await_resume()` withdraws the queued wake before returning a value or throwing. A named awaiter can live across the next suspension without the old wake ending it. Each wait keeps its place on the scheduler that queued it. Normally the drain has already popped that place, so the check needs no lookup (`awaiter_base::leave_queue()` and `detail::queued_wait::leave()`, Huly QB-1284).
- **Queue-backed awaiters retract their own entry** — and several also *repair* the object they were parked on. A destroyed `sem.acquire()` that had already been granted a permit calls `release()` so capacity does not erode by one permanently (`sync.h:133-135`); a destroyed `mtx.lock()` whose wait is no longer in the queue means `unlock()` already handed it ownership, so it unlocks rather than leaving the mutex locked with no holder (`sync.h:499-500`); an auto-reset `async_event` re-`set()`s a consumed-but-unclaimed signal (`sync.h:1239-1240`); a destroyed `ch.recv()` or `recv_for()` whose sender already handed it a value gives that value back through the channel's own hand-off -- to a receiver or a select waiter parked since, to the buffer only when nobody can take it -- so the message is not lost (`channel.h:477-483`, `:841-863`, `:1415-1438`). The send side has nothing to repair: a parked `ch.send()` or `send_for()` is served by its wake, which hands the value over before resuming it, so a sender reclaimed after its wake has sent, exactly once (Huly QB-272) -- unless that hand-off threw: the wake then tells that sender alone and resumes it to rethrow, and a sender reclaimed before it resumes takes that exception with its frame, unsent and untold (QB-1306).
- **Combinators tear down what they spawned, in a fixed order.** `when_any`'s loser reclaim destroys the branch's spawned runner **first** — so the inner task's `continuation_`, which points at that frame, can never be resumed — then `forget`s the inner frame, then destroys the inner `task`, whose destructor stops any watcher it was parked on (`combinators.h:505-514`). Getting that order wrong is a use-after-free, which is why the source spells it out.

`~task()` is the blunt instrument at the bottom of all this: for a frame still in flight it calls `forget_frame_if_current(handle_)` and then `handle_.destroy()` (`task.h:860-863`). It does not wait, does not resume, and does not cancel cooperatively — the frame is destroyed where it sits, running the destructors of every live local. Every property above is what makes that safe.

One consequence for your own code: **a coroutine's locals are destroyed at `co_return`, not when the frame is later freed.** Anything a deferred operation needs must be owned by the frame — a parameter or a capture — not borrowed from a caller's stack.

### One notable inconsistency

`when_any`'s two overloads deliver a winning branch's exception differently. The variadic form **carries** it in `when_any_result::exception` and rethrows only when you call `get<T>()` or `rethrow_if_exception()` (`combinators.h:384`, `:388`, `:407`). The `std::vector<task<T>>` overload **rethrows directly** from `await_resume` (`combinators.h:691-692`). Same situation, opposite delivery.

`with_retry_until` has a similar edge: unlike both `with_retry` overloads it has **no** `try`/`catch`, so a throwing factory propagates immediately with no retry at all, and its `retry_exhausted` carries a null `last_error` (`retry.h:348-382`).

## Synchronization primitives

`coroutine/sync.h` provides primitives that suspend the coroutine instead of blocking the OS thread. They rely on cooperative single-thread scheduling for mutual exclusion — no OS locks are involved.

```cpp
// src: derived from qb/src/qb/io/async/coroutine/sync.h
#include <qb/io/async/coroutine.h>
using namespace qb::io::async;

// ── Counting semaphore ────────────────────────────────────────────────
semaphore sem(3);                              // 3 permits
co_await sem.acquire();
sem.release();
auto guard = co_await sem.scoped_acquire();    // RAII: release on scope exit
co_await sem.acquire(token);                   // cancellation-AWARE overload:
                                               // cancel() wakes it, throws cancelled_error

// ── Async mutex ───────────────────────────────────────────────────────
async_mutex mtx;
co_await mtx.lock();
mtx.unlock();
auto lk = co_await mtx.scoped_lock();          // RAII unlock

// ── Read/write lock ───────────────────────────────────────────────────
async_rw_lock rw;
{ auto r = co_await rw.scoped_read_lock();  /* concurrent reads */ }
{ auto w = co_await rw.scoped_write_lock(); /* exclusive write  */ }

// ── Barrier (reusable rendezvous) ─────────────────────────────────────
barrier b(4);
co_await b.arrive_and_wait();                  // wait for all 4 arrivals

// ── Event (manual- or auto-reset) ─────────────────────────────────────
async_event ready;                             // manual-reset: set() wakes all
ready.set();
co_await ready.wait();
async_event gate(/*auto_reset=*/true);         // auto-reset: set() wakes one
gate.set();

// ── Latch (one-shot countdown) ────────────────────────────────────────
async_latch latch(3);
latch.count_down();                            // non-suspending
co_await latch.wait();                         // resume when count reaches 0

// ── RAII helpers (run a synchronous callable while holding the resource)
co_await with_semaphore(sem, [] { return do_sync_work(); });
co_await with_lock(mtx,     [] { return do_sync_work(); });
```

Notes grounded in the headers: the mutex methods are `lock()` / `unlock()` / `scoped_lock()`; the read/write lock exposes `lock_read()` / `lock_write()` / `unlock_read()` / `unlock_write()` plus the RAII `scoped_read_lock()` / `scoped_write_lock()`. `async_event(bool auto_reset = false, bool initially_set = false)`. `with_semaphore` and `with_lock` take a *synchronous* callable and return its result (they `co_return f()`), not a task factory. Over-releasing a semaphore is a no-op; unlocking an unheld mutex or rw-lock asserts in debug builds.
<!-- src: qb/src/qb/io/async/coroutine/sync.h:273 (acquire), :388 (scoped_acquire), :539 (lock), :562 (unlock), :629 (scoped_lock), :947/:953 (scoped_read/write_lock), :847/:858 (unlock_read/write), :1113 (arrive_and_wait), :1194 (async_event ctor), :1289 (set), :1399 (count_down), :1560/:1591 (with_semaphore/with_lock), :306/:563 (no-op / assert) -->

Two properties are worth spelling out because they are the reason these primitives exist at all rather than `std::mutex` and friends. **The rw-lock is writer-preferring**: a reader is admitted only when no writer holds *and* `_write_waiters` is empty (`sync.h:751`), so a steady stream of readers cannot starve a writer. And **`semaphore::acquire(cancellation_token)` is the one cancellation-aware primitive in the whole layer** (`sync.h:284`) — everything else here is woken only by a matching `release()`, `unlock()`, `set()` or arrival. `with_semaphore` uses the *non*-token overload (`sync.h:1562`).

**A free lock is taken without suspending** (since 3.3, Huly QB-287). `co_await mtx.lock()`, `rw.lock_read()` and `rw.lock_write()` on a lock that is free for the caller complete synchronously in `await_ready`, as `sem.acquire()` with a free permit always did (`sync.h:507-512`, `:750-755`, `:811-816`, `:146-154`): `co_await mtx.lock()` is not a yield point when nobody holds the mutex, and a loop that counted on it to let other coroutines run must `co_await sleep(0ms)`, the cooperative yield. Until 3.3 a free lock was granted, the coroutine queued and suspended, and a grant on that path could not be given back if the frame was reclaimed before it resumed (a `when_any` loser): the mutex stayed locked with no holder, a reader count leaked, the write lock stuck. FIFO is the other half of the contract: `unlock()` hands the lock to the first waiter without releasing it (`sync.h:566-570`), so a newcomer arriving before that waiter resumes queues behind it, and every hand-off of the rw-lock keeps it held the same way. Queued readers are never stranded either: when the last waiting writer is reclaimed, the readers that queued behind it are admitted at once (`sync.h:981-984`, Huly QB-288).

## Channels

`coroutine/channel.h` defines a single-thread `channel<T>` for handing values between coroutines. It is non-copyable and non-movable; the capacity defaults to `0` (rendezvous: a send and a recv meet directly with no buffering).

```cpp
// src: derived from qb/src/qb/io/async/coroutine/channel.h
#include <qb/io/async/coroutine.h>
using namespace qb::io::async;
using namespace std::chrono_literals;

channel<int> ch(/*capacity=*/16);

// Producer
co_await ch.send(42);                          // suspends if the buffer is full
bool sent = ch.try_send(42);                   // non-blocking

// Consumer
std::optional<int> v = co_await ch.recv();     // empty optional when closed
std::optional<int> w = ch.try_recv();          // non-blocking

// Timed member operations
std::optional<int> r = co_await ch.recv_for(200ms);   // empty on timeout
bool ok               = co_await ch.send_for(7, 200ms); // false on timeout

ch.close();                                    // wakes pending recvs with empty;
                                               // pending sends throw channel_closed

// Pipeline utilities (free functions / factories)
co_await transform(in_ch, out_ch, [](int x) { return x * 2; });
co_await filter   (in_ch, out_ch, [](int x) { return x % 2 == 0; });
std::vector<int> all = co_await collect(in_ch);

auto chan          = make_channel<int>(16);              // std::unique_ptr<channel<int>>
auto [in_p, out_p] = make_pipeline<int, int>(            // pair of shared_ptr handles: in, out
    [](int x) { return x + 1; });
```

`recv_for` / `send_for` are **member functions** (`ch.recv_for(timeout)` returns `task<std::optional<T>>`; `ch.send_for(value, timeout)` returns `task<bool>`). `send(value)`/`recv()` return awaiters; `recv()` yields `std::optional<T>` that is empty once the channel is closed, while `send(value)` throws `channel_closed` on a closed channel. `make_channel` returns a `std::unique_ptr`, so the caller owns the channel's lifetime; `make_pipeline` returns two `std::shared_ptr` handles whose lifetime rules come below.

What `close()` does to each parked party is worth a table of its own, because the three answers differ (`channel.h:589-607`):

| Parked on | After `close()` |
|---|---|
| `recv()` / `recv_for()` | resumes with `std::nullopt` — never an exception, and a value still in `_buffer` is drained first (`channel.h:521-522`) |
| `send()` | resumes and **throws `channel_closed`** — a parked sender is resumed without a hand-off by `close()`, or by a wake whose hand-off of its value threw, and then throws that exception instead (`channel.h:384-389`) |
| `send_for()` | resumes and returns **`false`** — no exception: it reports whether a wake handed its value over, and `close()` hands nothing (`channel.h:1003`, `:1107-1119`) |
| `select()` | resumes with `closed == true` and an empty `value` (`channel.h:605`) |

`~channel()` clears its liveness flag **before** calling `close()`, and the order is load-bearing: `close()` only *schedules* the resumes, so by the time they run the channel is gone and every awaiter must be able to answer from its own state alone (`channel.h:218-224`). A parked `recv` then returns `nullopt`, a parked `send` throws, a parked `send_for` returns `false` — the same answers as a plain close, reached without touching the freed object.

**A parked sender is served by its wake** (since 3.3, Huly QB-272). When room appears for a parked `send()` or `send_for()` — a slot freed by a receive, a receiver or a `select()` / `recv_for()` that parks — the first parked sender's value is handed over on the spot, to that receiver, select waiter or slot, and only then is the sender resumed, already done (`channel.h:1460-1477`). Every send goes through the one hand-off, `deliver()`: a waiting receiver, then a live select waiter, then a free buffer slot (`channel.h:1246-1264`). The buffer therefore never holds more than `capacity()` values through a send, a capacity-0 channel never buffers one, and parked senders are served in FIFO order; the one value that goes past the capacity is a value a receiver was handed and never read (its frame reclaimed first) when nobody is parked to take it back: the buffer keeps it rather than lose it (`channel.h:1415-1438`). A receive that parks takes that place beforehand, so the way back asks for no memory: refused, it is the `co_await` that would have parked that throws `std::bad_alloc` (since 3.4, Huly QB-1306). Until 3.3 the sender was only woken and delivered when it resumed, so a `try_send` or a fast-path send running in between took the freed room, and the woken sender then buffered past the capacity. One consequence to know when a send races in a `when_any`: a sender reclaimed after its wake has sent — its value is in the channel exactly once, as a `send_for` woken before its timer always was.

`recv_for` has a **move-only caveat the header documents explicitly** above `recv_for` (`channel.h:769-783`): its slow path parks as a select registration whose state type-erases the value through `std::any`, so for a `T` that is not copy-constructible a parked `recv_for` can only ever resolve as a timeout -- the value stays in the channel for the next `recv()`. `send_for` has no caveat of its own: its slow path keeps the value itself (`channel.h:1022`) and the wake hands it to a parked receiver or a free slot, move-only or not. It only does not count a parked `recv_for` or `select()` as a taker for a move-only `T`, since no send can serve one, so beside one it waits for a receiver or a slot until its deadline (`channel.h:997-1000`). For a move-only payload a timed receiver must take promptly, box it in a copyable handle, or use `recv()` with an outer `with_deadline`. A parked `recv_for` or `send_for` holds a watchdog `ev_timer` on its thread's loop and is registered with the scheduler while it is armed, as a `sleep()` is: the listener's teardown destroys it with the frames the scheduler owns when a spawned coroutine waits, and leaves it to its task when a task driven by hand does (Huly QB-1220); a frame kept beyond that listener may be destroyed after it, as a parked `sleep()` may: the loop detached the watchdog when it was destroyed, and the destructor reaches no scheduler that is gone (since 3.4, Huly QB-1246; `channel.h:841-846,1048-1051`).

**A pipeline lives as long as its handles** (since 3.3, Huly QB-981). `make_pipeline<T, U>(f, buffer_size = 10)` returns two `std::shared_ptr` handles, `in` and `out`, and spawns a worker that sends `f(v)` to `out` for every `v` that `in` receives, and closes `out` once `in` is closed or `f` throws. A worker that ends otherwise than by `in` closing closes `in` too -- `f` or a send threw, logged at WARN with its `what()` (with `QB_WITH_LOGGING`, the default), a `channel_closed` `f` throws itself included; or the consumer closed `out`, which the worker meets at its next send, the value it then holds transformed and dropped --: its producers are refused there -- `send()` throws `channel_closed`, `try_send()` and `send_for()` return false -- instead of parking for ever (since 3.4, Huly QB-1283: a throwing `f` was dropped without a word, and `in` left open), so a producer that feeds a pipeline whose consumer may stop catches `channel_closed`. The worker co-owns both channels, so it never touches a freed one, and the handles — every copy of them included — share one lease on it, the lease `backpressure()` and `debounce()` hold on their producer ([Async streams](#async-streams)). When the last handle goes, the worker is destroyed wherever it waits, `in` closed or not: it transforms nothing more, and values still buffered in either channel go with the channels. So keep a handle for as long as you read `out`, and hand a coroutine that feeds or reads the pipeline beyond your own handles a copy of the handle, never a raw pointer. Until 3.3 a pipeline dropped without closing `in` left its worker parked for the life of the thread, holding the two channels and everything `f` captured.
<!-- src: qb/src/qb/io/async/coroutine/channel.h:207 (capacity default 0), :403 (send), :543 (recv), :791 (recv_for), :1003 (send_for), :565/:576 (try_send/try_recv), :589 (close), :1524 (make_channel), :1705 (make_pipeline), :1625/:1647/:1669 (transform/filter/collect) -->

### `select` — first ready channel wins

```cpp
auto res = co_await select(ch_int, ch_string);   // select_result
if (res.closed)          handle_closed_channel(res.index);
else if (res.index == 0) use(res.get<int>());
else                     use(res.get<std::string>());
```

`select(...)` returns `select_result { size_t index; bool closed; std::any value; }`: `index` is the 0-based channel that won, `closed` is true when that channel was closed (the value is then empty), and `get<T>()` casts the received value. The immediate pass checks every channel for **data before checking any for closure**, deliberately, so a closed channel in the set cannot starve a live one (`channel.h:1795-1820`).

A receive that ends before it reads the value a channel handed it — a `when_any` loser, a cancelled scope — gives that value back, whichever form it is: `recv()` and `recv_for()` (`channel.h:463-484`, `:841-863`), and since 3.4 `select()` (`channel.h:1896-1901`, Huly QB-1343), which dropped it before. The value goes to a waiter parked since, or to the buffer of the channel it came from, before the values sent after it (since 3.4; it went behind them); it ends with the `select` only when that channel is gone. A `select` also retracts its registrations from the channels still alive as it goes (Huly QB-273), so no channel keeps an entry of one that is gone.

A value that a receive gave back reaches a parked `select()` or `recv_for()` another way (since 3.4, Huly QB-1306). Their result is a `std::any`, which may ask for memory, and the frame that gives the value back is being destroyed: nobody there could hear of a refusal. The waiter is woken with a claim on the value, which stays in the channel, out of reach of the other readers, and takes it as it resumes. Refused then, its `co_await` throws and the value goes to the next one; destroyed first, the same. A `select()` that was refused may be awaited again. A sender that hands its value to a `select()` is still there to be told: the refusal is its exception, and the waiter stays parked. A `T` whose move can throw is copied on its way back when it can be copied, so that the original stays until the copy is made; a construction that throws there ends that value. The awaiters do all this. A program that registers a `select_entry` by hand calls `finish_select(entry)` on the channel that won before it reads the state.
<!-- src: qb/src/qb/io/async/coroutine/channel.h:1765 (select_result), :1945 (select variadic), :2067 (select vector) -->

> A `channel<T>` is single-thread only. Its destructor clears an internal liveness flag *before* closing, so a parked sender or receiver whose frame is torn down does not touch freed channel memory. `channel_range` (and `async_stream::from_channel`) drain non-blocking and stop at the first empty slot — use [`async_stream`](#async-streams) for true async iteration, and prefer `from_channel_shared` to avoid the borrowed-reference lifetime trap.
<!-- src: qb/src/qb/io/async/coroutine/channel.h:218-227 (dtor clears _alive before close), :1554-1611 (channel_range does not suspend, Factbook); stream.h:172/:184 -->

## Structured concurrency: `coroutine_scope`

`coroutine/scope.h` groups child coroutines and bounds their lifetime to the scope.

```cpp
// src: derived from qb/src/qb/io/async/coroutine/scope.h
#include <qb/io/async/coroutine.h>
using namespace qb::io::async;
using namespace std::chrono_literals;

task<void> structured_work() {
    coroutine_scope scope;                       // default policy: cancel_all

    scope.spawn(worker_a());
    scope.spawn(worker_b());
    scope.spawn([cap]() -> task<void> { co_await process(cap); });  // closure-owning

    co_await scope.join_all();                    // wait for all children
    // size_t winner = co_await scope.join_any();  // wait for the first
    // bool   all_ok = co_await scope.join_all_for(2s);  // bounded wait

    scope.cancel_all();                           // signal the scope's token
    scope.rethrow_if_error();                     // re-throw the first failure
}

// RAII wrapper
co_await with_scope([](coroutine_scope& s) -> task<void> {
    s.spawn(worker());
    co_await s.join_all();
});

// Bounded-concurrency map: f comes BEFORE max_concurrency
std::vector<Result> out = co_await parallel_map(
    items,
    [](Item it) -> task<Result> { co_return process(it); },
    /*max_concurrency=*/4);

// Loop while a synchronous predicate holds; factory returns a fresh task each turn
co_await repeat_while(
    []        { return make_iteration_task(); },   // factory → task<void>
    []         { return should_continue(); });      // predicate → bool
```

`join_any()` returns `task<size_t>` (the index of the task that completed first — in completion order, so a task that finished before the caller resumed does not win by a lower index — or `total_count()` at once when the scope holds no task — never spawned into, or emptied by `prune_completed()`); `join_all_for(qb::duration)` returns `task<bool>`. The cleanup policy on scope destruction is one of `cancel_all` (default — signals the scope token), `join_all` (best-effort; children keep running via the shared scope state if you forgot to `co_await join_all()`), or `detach`. `parallel_map(items, f, max_concurrency = 10)` takes the mapping function *before* the concurrency limit; `repeat_while(factory, should_continue, cancel_token = {})` calls `should_continue()` synchronously and `factory()` to build each iteration's task. The ready-made `joining_scope`, `cancelling_scope`, and `detaching_scope` subclasses fix the policy.
<!-- src: qb/src/qb/io/async/coroutine/scope.h:82 (cleanup_policy), :178 (default cancel_all), :253/:283 (spawn task/Callable), :416 (join_all), :493 (join_any), :579 (join_all_for), :722/:731/:740 (scope subclasses), :820 (with_scope), :837 (repeat_while), :883 (parallel_map) -->

## Generators

`coroutine/generator.h` provides pull-based sequences.

### Synchronous `generator<T>`

Uses `co_yield`; `co_await` is disallowed (`await_transform` is deleted). Supports range-for.

```cpp
// src: derived from qb/src/qb/io/async/coroutine/generator.h
#include <qb/io/async/coroutine.h>
using namespace qb::io::async;

generator<int> fibonacci(int n) {
    int a = 0, b = 1;
    for (int i = 0; i < n; ++i) {
        co_yield a;
        std::tie(a, b) = std::pair{b, a + b};
    }
}

for (int v : fibonacci(10)) { use(v); }

auto gen   = range(0, 100);        // generator over [0, 100)
auto inf   = iota(0);              // infinite: 0, 1, 2, …
auto fromv = from_range(my_vector);
auto fromi = from_iterator(my_vector.begin(), my_vector.end());
```

A `generator<T>` must outlive any iterator over it; a throwing generator body surfaces the exception to the consumer rather than appearing as normal exhaustion. `collect_to_vector(gen)` has two overloads: an lvalue-reference one that drains a named generator in place, and an rvalue one so a composed pipeline — `collect_to_vector(take(range(0, 100), 4))` — can be drained in a single expression, matching every other helper in the family (all of which take their generator by value).

#### The transforms, and which of them consume the source

Both generator kinds carry the same operation set under the same names — the argument type picks the
overload, which is why there is no prefix on either side. What a reader has to know is not the names but
which ones **consume**:

| | lazy — returns a generator | terminal — drains the source |
| --- | --- | --- |
| `generator<T>` | `take` · `skip` · `map` · `filter` · `concat` | `for_each` · `reduce` · `collect_to_vector` |
| `async_generator<T>` | `take` · `skip` · `map` · `filter` | `for_each` · `reduce` · `collect_to_vector` · `map_to_vector` · `filter_to_vector` |

```cpp
// Lazy composes, and the composition is the reason to prefer it: nothing is produced that nobody asked
// for. This pulls exactly three values out of an INFINITE source.
auto first3 = collect_to_vector(take(map(iota(1), [](int v) { return v * v; }), 3));

// Terminal, so the source is gone afterwards. The seed comes FIRST, as in std::ranges::fold_left.
auto total  = reduce(range(1, 11), 0, std::plus<int>{});
for_each(range(0, 3), [](int v) { use(v); });
```

`map_to_vector` and `filter_to_vector` exist only on the async side and are **eager**: they run the source
to exhaustion and hand back a `task<std::vector<…>>`. They are not spelled `map`/`filter` on purpose —
those are lazy here and on `async_stream`, and one word cannot mean "lazy" in one family and "eager, and
it consumed your generator" in another. If you want the eager result from a lazy chain, say so:
`co_await collect_to_vector(map(src, f))`.

One property is worth relying on: **`take(gen, n)` pulls exactly `min(n, size(gen))` values and never one
more.** The limit is tested before the source is resumed. Over `iota` an extra pull would cost nothing,
which is exactly why the opposite behaviour survived for so long; over a source whose body reads a row, a
token or a socket byte, that pull is a side effect nobody asked for.
<!-- src: qb/src/qb/io/async/coroutine/generator.h:78 (generator), :165 (await_transform deleted), :624 (collect_to_vector lvalue), :651 (collect_to_vector rvalue), :677 (from_range), :718 (from_iterator), :733 (iota), range/repeat (:750/:765) -->

### Asynchronous `async_generator<T>`

Combines `co_yield` with `co_await`, so each element can wait on the event loop.

```cpp
async_generator<std::string> read_lines(std::string path);   // co_await + co_yield inside

co_await for_each(read_lines("log.txt"), [](std::string line) {
    process(line);                                            // synchronous consumer
});
co_await for_each(read_lines("log.txt"), [](std::string line) -> task<void> {
    co_await store(line);                                     // async consumer
});

std::vector<std::string> all = co_await collect_to_vector(read_lines("log.txt"));
auto sizes = co_await map_to_vector   (read_lines("f"), [](auto const& s) { return s.size(); });
auto kept  = co_await filter_to_vector(read_lines("f"), [](auto const& s) { return !s.empty(); });
auto total = co_await reduce(read_lines("f"), std::size_t{0},
                                [](auto acc, auto const& s) { return acc + s.size(); });
```

`reduce(gen, init, reducer)` takes the seed before the reducer.
<!-- src: qb/src/qb/io/async/coroutine/generator.h:342 (async_generator), :891 (take), :905 (skip), :930 (map, lazy), :941 (filter, lazy), :964 (for_each), :994 (reduce: init then reducer), :1012 (collect_to_vector), :1038 (map_to_vector, eager), :1057 (filter_to_vector, eager) -->

#### Frames and promises

A generator's frame is aligned to the cache line, as a task's is (3.4). C++20 does not align a coroutine frame for what it holds: the frame is placed where the promise type's `operator new(size)` puts it -- `::operator new(size)`'s 16-aligned block when there is none -- and GCC, clang and clang-cl lay it out from that address as if it were aligned for its most strictly aligned member; MSVC realigns it itself. Until 3.4 the generators had no `operator new`, so a `generator<E>` of a `qb::Event` -- every event is cache-line aligned -- had its promise, and a body that kept an `alignas(64)` local across `co_yield` had that local, at 16, 32 or 48 mod 64 on those three compilers (measured with g++ 14, clang 19 and clang-cl 22; MSVC 19.51 aligned every frame): undefined behaviour, and a segmentation fault wherever aligned vector moves are emitted -- an AVX target, `-march=native` or an x86-64-v3 distribution's default. Where the block comes from follows who owns the frame. An `async_generator<T>` is resumed by its loop's scheduler, as a task is, so it takes `task<T>`'s pool, `detail::CoroutineFrameAllocator`, and keeps a task's rules: its frame is made and destroyed on its loop's thread (one destroyed on another goes to that thread's free list), counts in the pool's `live_frames`, and AddressSanitizer sees a pooled frame reused, never freed. A `generator<T>` is a plain value, which a program may move to another thread and destroy there, so it takes neither the pool -- whose per-thread free lists kept a frame freed on another thread until that thread exited -- nor the aligned `::operator new`, which glibc serves off its fast path (296 instructions a generator made, advanced once and destroyed, against 216 with `malloc`; callgrind, g++ 14 Release, glibc 2.41): its `operator new` takes an ordinary block `frame_alignment()` bytes larger and places the frame at its first aligned address past the word that keeps the block's own (218 instructions). That alignment is the cache line (`kAlign`), or the promise's own when it is stricter, so a `generator<T>` of a value aligned past the cache line has its promise aligned. So do a `task<T>` and an `async_generator<T>` of one (3.4): past `kAlign` their promise takes a realigned block (`CoroutineFrameAllocator::allocate_realigned`) instead of a pool block, counted in the pool's `live_frames` as a pool block is -- 366 instructions a `task<Ev128>` made, awaited and destroyed, against the 276 of the pool block that misaligned it; at or below `kAlign` not one instruction changed. MSVC compiles the three for such a `T` since 3.4. It refuses a by-value parameter aligned past 64 (error C2719: 8 to 64 accepted, 128 and 256 refused, measured with MSVC 19.51 on x64), and `yield_value` and `return_value` took the operand of `co_yield` and `co_return` as one. On MSVC, for such a `T` and only there, a `T const &` overload now takes an lvalue (and a const rvalue) and a `T &&` one the rest: an lvalue is still copied once and an rvalue never, each call as `noexcept` as it would be. Everywhere else the operand is still a by-value parameter, so every `co_yield` and `co_return` means what it did -- a reference everywhere would have refused a volatile scalar, a `T` whose copy constructor takes `T &` and a type with ref-qualified conversions to `T const &` and to `T &&`, and changed what a forwarding constructor, an explicit move constructor, a move-assignment that swaps, a one-element brace and the `noexcept` of a call whose move can throw do. On MSVC a `T` aligned past 64 meets five of these: a non-const lvalue reaches its copy constructor rather than an unconstrained forwarding one; an explicit move constructor is used, a copy fewer; a move-assignment that swaps hands the previous value back to the operand; and a copy constructor taking `T &`, or an rvalue converting to `T` through conversion functions qualified by value category, does not compile. qb's other templates that take a `T` by value -- `shared_task<T>`, `channel<T>`, `single_generator`, `iota`, `range`, `repeat`, `repeat_n`, and stream.h's `single`, `range_stream`, `repeat_value` and `timer` -- still refuse such a `T` on MSVC. What no allocator can align is a frame local aligned past both the cache line and its promise's alignment: an `operator new(size)` is not told it, and GCC, clang and clang-cl give it no more than the frame's base. The same holds in qb's own coroutines, which keep the value they read as a local: `collect()`, `for_each()` or `count()` on a stream of a `T` aligned past 64 may hold it off its alignment, where `reduce()` into an accumulator aligned as `T` does not. A coroutine type of your own whose promise or locals are over-aligned needs an `operator new` that returns blocks aligned for them.

The promise is built empty, whatever the coroutine's arguments, so `next()` returns what the body yields. A coroutine's promise is initialised from the coroutine's arguments whenever that is viable, and until 3.4 both promise types were aggregates, which C++20's parenthesized aggregate initialisation made viable on GCC, clang and clang-cl whenever the arguments, in order, could initialise the promise's first members: a generator whose one argument converts to `T` started with that argument as its value, and `next()` returned it without running the body -- `single_generator(42)` gave 42 twice, `iota(5)` began 5, 5, 6 -- and an `std::exception_ptr` argument after it was rethrown by the first `next()`, for both generators. A range-for never showed the first: `begin()` always runs the body to its first `co_yield`. `task<void>`'s promise had the same shape, its first member the stored exception: a free `task<void>` coroutine whose one argument is an `std::exception_ptr` -- an error handler -- was awaited as if it had thrown that exception, and its body never ran.
<!-- src: qb/src/qb/io/async/coroutine/generator.h:93 (frame_alignment, generator), :98 (operator new, generator), :114 (promise_type, generator), :348 (QB_CORO_PROMISE_POOLED_NEW_DELETE, async_generator), :356 (promise_type, async_generator), :145 (yield_value, generator), :412 (yield_value, async_generator); qb/src/qb/io/async/coroutine/task.h:240 (CoroutineFrameAllocator), :249 (kAlign), :1071 (promise_type, task<void>), :515 (operand_by_reference), :751 (return_value) -->

## Async streams

`coroutine/stream.h` adds a lazy, composable `async_stream<T>` over asynchronous sources.

```cpp
// src: derived from qb/src/qb/io/async/coroutine/stream.h
#include <qb/io/async/coroutine.h>
using namespace qb::io::async;
using namespace std::chrono_literals;

// Sources
auto s1 = async_stream<int>::from_vector({1, 2, 3, 4, 5});
auto s2 = async_stream<int>::from_channel(ch);            // ch must outlive the stream
auto s3 = async_stream<int>::from_channel_shared(ch_ptr); // shared ownership, no UAF
auto s4 = range_stream(1, 101);                           // [1, 100]
auto s5 = interval(100ms);                                // async_stream<size_t>: 0,1,2,…

// Lazy transforms (chainable)
auto pipeline = [] {
    return async_stream<int>::from_vector({1, 2, 3, 4, 5, 6})
        .map([](int v) { return v * v; })
        .filter([](int v) { return v % 2 == 0; })
        .take(5)
        .skip(1);
};

// Each terminal consumes its stream. Build a fresh pipeline for each call.
// Reusing a moved-from stream can throw std::bad_function_call.
co_await pipeline().for_each([](int v) { use(v); });        // sync sink
std::vector<int>   v   = co_await pipeline().collect();
std::optional<int> hd  = co_await pipeline().first();
size_t             n   = co_await pipeline().count();
int                sum = co_await pipeline().reduce(0, [](int a, int b) { return a + b; });
bool               any = co_await pipeline().any([](int v) { return v > 10; });
bool               all = co_await pipeline().all([](int v) { return v > 0; });
std::optional<int> hit = co_await pipeline().find([](int v) { return v == 36; });
co_await pipeline().drain_to(out_channel);

// Combining
auto merged = merge_streams(std::vector{stream_a, stream_b});      // async_stream<T>
auto zipped = zip(stream_of_ints, stream_of_strings);             // pairs
```

The numeric source is `range_stream(start, end)` (there is no `async_stream<T>::range`). `merge_streams` takes a `std::vector<async_stream<T>>`; `zip(a, b)` yields `async_stream<std::pair<T, U>>`; `reduce(initial, f)` takes the seed then the reducer, and its accumulator need not be the element type; `for_each` also accepts a callable returning `task<void>` for an async sink.
<!-- src: qb/src/qb/io/async/coroutine/stream.h:172/:184/:192 (from_channel/_shared/_vector), :976 (range_stream), :925 (interval), :784 (merge_streams), :837 (zip), :230/:247/:264/:280 (map/filter/take/skip), :450/:458/:466/:497/:505/:514/:523/:532/:542 (for_each/collect/first/reduce/count/any/all/find/drain_to) -->

`backpressure(max_buffer[, semaphore])` and `debounce(delay)` run their source in a producer coroutine of their own — eagerly for `backpressure`, from the first pull for `debounce`. That producer lives as long as its source or the stream, whichever ends first: the stream and every copy of it hold it, and when the last one is gone — an early terminal (`first`, `take`, `any`, `find`), a stream dropped unread — the producer is destroyed wherever it waits, pulls nothing more from the source, and a caller-supplied semaphore gets back every permit it held. Values already pulled and buffered go with the stream (Huly QB-289). The lease is the one `make_pipeline`'s handles hold on its worker ([Channels](#channels), Huly QB-981): a single mechanism, `detail::worker_lease`, which spawns the coroutine, keeps its handle in a slot the coroutine clears when it ends, and destroys it through `CoroutineScheduler::cancel_spawned()` when the last handle goes.
<!-- src: qb/src/qb/io/async/coroutine/stream.h:118-143 (producer_lease), :351 (debounce), :564 (backpressure), :723/:749 (the two producers); qb/src/qb/io/async/coroutine/utils.h:435 (worker_lease) -->

## Safe integration with `qb::Actor`

Under `qb-core`, each `VirtualCore` runs one thread, one listener, and one coroutine scheduler. The actor dispatch model assumes a handler runs to completion with exclusive access to its actor's state — but a `co_await` *yields the thread*, letting other handlers run in between. A coroutine that touches actor members across a suspension point is therefore a single-thread data race, and the actor may even be destroyed while the coroutine is parked.

The supported integration points are `Actor::spawn` and `Actor::spawn_detached`. Both launch an *isolated* coroutine and may communicate back only through events. `spawn` is the recommended default: the coroutine is *scoped* to the actor (cancelled when the actor is killed) and receives a `qb::ScopedCoroContext` with cancellation-aware operations, usable with the free `qb::ask()` request/reply helper. `spawn_detached` is the explicit fire-and-forget variant: it receives a plain `qb::CoroContext` (an `ActorId`-by-value handle) and is not cancelled on kill; another actor must keep the same core running if it must finish after its parent dies. The example below uses `spawn`.

```cpp
// src: derived from examples/03-coroutines/02-actor-coroutines.cpp
#include <qb/actor.h>
#include <qb/io/async/coroutine.h>
#include <memory>
#include <string>

// Event payloads must be trivially RELOCATABLE. The runtime moves an event with raw
// memcpy — reply/forward byte-recycle it, on the same core too, and a cross-core hop
// copies it twice — and a short std::string points
// into its own inline buffer on libstdc++, so a by-value one is invalid on every path.
// Box dynamic text so only the heap pointer travels (or use qb::string<N> when the
// length has a known bound). Note `request_id`, not `id`: qb::Event already has an
// `id` member (the event type id), and shadowing it stops the event from compiling.
struct StartProcessing : qb::Event {
    int                                request_id;
    std::shared_ptr<const std::string> data;
    StartProcessing(int rid, std::string d)
        : request_id(rid)
        , data(std::make_shared<const std::string>(std::move(d))) {}
};
struct ProcessingComplete : qb::Event {
    int                                request_id;
    std::shared_ptr<const std::string> result;
    uint64_t                           ns;
    ProcessingComplete(int rid, std::string r, uint64_t n)
        : request_id(rid)
        , result(std::make_shared<const std::string>(std::move(r)))
        , ns(n) {}
};

class CoroWorker : public qb::Actor {
    int processed_ = 0;
public:
    qb::io::async::task<bool> onInit() override {
        registerEvent<StartProcessing>(*this);
        registerEvent<ProcessingComplete>(*this);
        co_return true;
    }

    // Synchronous handler — runs with exclusive access to actor state.
    void on(StartProcessing& req) {
        int      rid   = req.request_id;    // capture by VALUE only
        auto     data  = req.data;          // shared_ptr copy — the bytes are not copied
        qb::mono_time start = qb::mono_now(); // elapsed time is monotonic: time() is a date

        spawn([rid, data, start](auto ctx) -> qb::io::async::task<void> {
            // Isolated context: NO access to actor members here.
            std::string result = co_await AsyncService::process_data(*data);
            auto        ns     = static_cast<uint64_t>((qb::mono_now() - start).count());
            // `template` is required: ctx's type is dependent inside a generic lambda.
            ctx.template push<ProcessingComplete>(rid, std::move(result), ns);
        });
    }

    // Synchronous handler — exclusive access again.
    void on(ProcessingComplete& ev) {
        ++processed_;                       // safe: no suspension here
    }
};
```

`CoroContext` exposes exactly five members: `push<Event>(args…)` (send an event to the spawning actor — i.e. to `self`), `push_to<Event>(dest, args…)` (send to a specific `ActorId`), `broadcast<Event>(args…)` (fan out to every actor on all cores, mirroring `Actor::broadcast` — this is how `qb::require` sends its discovery ping), `id()`, and `time()`. Events sent to a now-dead actor are ignored, so the context is safe to use after any suspension. A `spawn` coroutine instead receives a `qb::ScopedCoroContext`, which derives from `CoroContext` and adds cancellation-aware operations (`sleep`, `until_cancelled`, `cancellation_point`, `cancellable`, `offload`). For request/reply, use the free helper `qb::ask(ctx, target, Event{...}, timeout)` (declared in `qb/core/patterns/request.h`): it sends `Event` to `target` and `co_return`s the same `Event` filled in by the responder's `reply()` — e.g. `auto r = co_await qb::ask(ctx, target, PriceQuery{"BTC"}, 500ms);`. `has_active_coroutines()` reports whether the actor still has spawned coroutines in flight.
<!-- src: qb/src/qb/core/Actor.h:1732 (class CoroContext), :1752 (push), :1764 (push_to), :1773 (broadcast), :1788 (time), :2369 (ScopedCoroContext), :1551 (spawn), :1514 (spawn_detached); qb/src/qb/core/patterns/request.h:337 (ask free helper); qb/src/qb/core/Actor.cpp:793,799 (__resolve_coro_scheduler__ binds a TLS scheduler if none is, then debug-asserts the actor's core thread) -->

| Rule | Reason | Source |
|---|---|---|
| Event handlers stay `void on(Event&)` | `registerEvent` requires a `void` handler; a `task<void> on(Event&)` breaks actor dispatch | `Actor.h:1026` |
| Use `spawn()` (or `spawn_detached()`) for coroutine work | isolates the coroutine from live actor state | `Actor.h:1551`, `:1514` |
| Capture by **value** inside the lambda | a reference (or `this`) dangles after the first `co_await` | `Actor.h:1473-1475`, `:1531-1533`; examples/03-coroutines/02-actor-coroutines.cpp:138 |
| Communicate via `ctx.push` / `ctx.push_to` | preserves message-passing semantics; an event addressed to an actor that is already gone finds no subscribed handler, so it is reported as a dead letter and disposed instead of delivered | `Actor.h:1751-1764` (`push` and `push_to`); `qb/src/qb/system/event/router.h:938-958` (missing destination → report), `:882-892` (dispose), `qb/src/qb/core/VirtualCore.cpp:1908-1913` (dead letter); when the event type itself is unregistered, `qb/src/qb/system/event/router.h:1578-1620` |
| Process results in a synchronous handler | guarantees exclusive access to actor state | `Actor.h:1469-1471` |

`spawn()` and `spawn_detached()` must be called on the actor's own `VirtualCore` thread (each debug-asserts that the calling thread runs the actor's `VirtualCore`). They are the only supported way to use coroutines inside an actor — `run`, `run_for` and `run_sync` block that thread, and [the framework's guard does not fire from a handler](./async_system.md#the-guard-and-what-it-actually-checks).

One corollary of [the cancellation table](#every-awaitable-and-what-cancellation-does-to-it) applies specifically here, and it is the sharpest thing on this page. `kill()` cancels the actor's coroutine scope, which **signals the token** — by itself that stops nothing.

A coroutine parked on a cancellation-aware operation unwinds promptly, because that awaiter registered a hook. All five of the context's own operations qualify: `ctx.sleep(d)` is `cancellable_sleep` (`src/qb/core/Actor.h:2412`), `ctx.until_cancelled()` is `check_cancelled` (`src/qb/core/Actor.h:2433`), `ctx.cancellable(t)` is `make_cancellable` (`src/qb/core/Actor.h:2445`), `ctx.offload(fn, args...)` is `make_cancellable` over an [`offload`](#offloading-blocking-work) — the kill ends the wait, the call runs on to its end on the pool and its result is discarded on the core (`src/qb/core/Actor.h:2476-2479`), and `qb::ask` links an embedded `cancel_hook` on the same token — no `std::function`, nothing allocated, unlinked in O(1) when the reply lands (`src/qb/core/Actor.h:2101`). `ctx.cancellation_point()` is a near relative rather than a member of that set: it returns a `yield_or_cancel` that shares the ready queue with other coroutines and checks cancellation on resume (`src/qb/core/Actor.h:2423`). It can resume in the same turn.

A coroutine parked on **anything else** is listening to nothing. It is neither woken nor unwound; it resumes when its own operation finishes, into a world where its actor is gone. The `CoroContext` makes that safe rather than fatal — an event addressed to a dead actor finds no handler and is disposed — but the work is not cancelled, and whatever it holds is not released until it completes. **To be interruptible, an unwrapped await must be wrapped**: `ctx.cancellable(op)`, `with_deadline(op, deadline, ctx.token())`, or a `when_any` against `ctx.until_cancelled()`.
<!-- src: qb/src/qb/core/Actor.cpp:799; qb/src/qb/io/async/listener.h:2490 (ensure_not_inside_ready_drain) -->

## Lifetime footguns

The most common coroutine bug in this layer is a dangling capture: a *temporary* lambda is destroyed as soon as its call expression finishes, but the coroutine frame may outlive it and reference its captures after the first suspension.

```cpp
// src: derived from qb/src/qb/io/async/coroutine.h, qb/src/qb/io/async/coroutine/task.h
using namespace qb::io::async;
using namespace std::chrono_literals;

// WRONG: temporary lambda is gone before the coroutine resumes
auto t = [&data]() -> task<void> {
    co_await sleep(100ms);
    use(data);                       // dangling reference
}();

// OK: store the lambda so it outlives its invocation
auto fn = [&data]() -> task<void> {
    co_await sleep(100ms);
    use(data);
};
coro_scheduler().spawn(fn());        // fn is alive throughout

// BEST: hand the lambda itself to spawn(); the closure is moved into an owning frame
coro_scheduler().spawn([data_copy = data]() -> task<void> {
    co_await sleep(100ms);
    use(data_copy);                  // copy lives in the coroutine frame
});

// WRONG: loop variable captured by reference
for (int i = 0; i < 5; ++i) {
    tasks.push_back([&i]() -> task<int> {
        co_await sleep(10ms);
        co_return i * 10;            // i is out of scope / wrong value
    }());
}

// OK: pass the loop variable as a by-value parameter (copied into the frame)
auto worker = [](int id) -> task<int> {
    co_await sleep(10ms);
    co_return id * 10;
};
for (int i = 0; i < 5; ++i) {
    tasks.push_back(worker(i));      // i is copied into the argument
}
```

Three rules cover every case: function parameters are copied into the coroutine frame, so passing data as an argument is always safe; the `spawn(Callable)` and `coroutine_scope::spawn(Callable)` overloads move the closure into an owning frame for you; and a coroutine local lives until `co_return`, not until the frame is destroyed. Note that a coroutine's locals are destroyed at `co_return` — not when the spawned frame is later freed — so anything a deferred operation needs must be owned by the frame (a parameter or a capture), not borrowed from a caller stack.
<!-- src: qb/src/qb/io/async/coroutine/scheduler.h:951-987 (spawn Callable), :1551 (invoke_owned_), task.h:892-893; coroutine.h (capture-safety guidance); io_invariants Factbook scheduler.h:984 -->

> **Scheduler teardown.** `~CoroutineScheduler` destroys every coroutine it owns: each spawned root with its chain down to the awaiter parked on a watcher, whose destructor stops it, then the frames queued and the frames completed -- and again, sixteen passes at most, while a destructor it ran spawned on it. It is what the listener's own destruction, `reset_coro_scheduler()` and a `VirtualCore`'s teardown always did (the last through `recycle_coro_scheduler()`, which keeps the scheduler and its storage for the next engine on the thread). Until 3.4 a scheduler owned directly abandoned its parked coroutines instead: they leaked, and one parked on a wait list ran on after its owner (Huly QB-1246). A scheduler now abandons -- destroying NOTHING, parked, queued and completed frames alike -- only in the orders where destroying would run code that cannot run: destroyed after its thread's `listener::current` (static storage, a thread_local built before the listener), destroyed on another thread than the one that built it, destroyed from inside one of its own coroutines (`std::exit()` in a coroutine body ends the thread's listener from inside it: no coroutine local is destroyed, the executing coroutine's or another's, and none queued behind it is resumed), and past the sixteenth pass, where it abandons what those passes left. It says so in every build: one WARNING line on stderr that names the order (written with `fputs`: no `std::cerr`, no lock of qb's -- it may be printed among the destructors of objects with static storage), and the coroutines it owned -- a root counted once, whatever it awaits -- added to `qb::io::async::abandoned_coroutine_frames_total()`, the process-wide tally (Huly QB-84). `recycle()` and `destroy_all_suspended()` do nothing in those orders. `listener::reset_coro_scheduler()` asked from one of the scheduler's own coroutines does nothing and says so on one line: the scheduler cannot go under its own `run_ready()`. A scheduler destroyed while it is the thread's current one unbinds itself (3.4, Huly QB-1220). A spawned coroutine that finishes under another scheduler of the thread -- resumed by hand, or queued there by the waker that fired -- is freed once, by that scheduler's drain or by its owner's `cancel_spawned()` if that comes first, and leaves its owner's bookkeeping, so the owner's reset no longer reads it (3.4, Huly QB-1243).

> **A task driven by hand is its own.** A `task` you resume yourself (`t.handle().resume()`) instead of spawning belongs to that `task` object, whatever it parks on. `destroy_all_suspended()`, `recycle_coro_scheduler()` and `reset_coro_scheduler()` destroy only what the scheduler owns, so such a frame survives them, parked: the scheduler drops it from its bookkeeping (it is not counted as abandoned), and the `task` destroys it once, when it goes. Until 3.4 the reset destroyed one parked on a `sleep()` or a socket wait, which the `task` destroyed again, and one parked on a channel's timed wait never timed out (Huly QB-1220). Its awaiter reaches the scheduler it registered with while that one lives, and the current one otherwise — never one that is gone — so a timer, a socket wait or a channel's timed wait still parked on its watcher when the reset runs wakes it later, through the scheduler current when it fires (binding the loop's if none is). So does a socket wait whose watcher had already fired, that watcher staying armed; a wait whose wake had already queued the frame in the scheduler the reset destroyed or recycled — a timer, a channel's watchdog or hand-off, a mutex or semaphore grant, an async completion — is not resumed. The reset unbinds the thread's current scheduler only when it is its own, so a temporary listener that never created one leaves the thread's bound; one that did took over as current, and leaves none bound — the next lookup binds the loop's. The other way round, a spawned coroutine may await across a reset a `task` it does not own — `co_await t` on a member, a shared slot, a variable of an outer scope: an lvalue await is a borrow, so the reset that destroys the coroutine clears that task's continuation, and the task finishes into nothing, for its owner to destroy (3.4, Huly QB-1243; its completion resumed the freed frame). `co_await std::move(t)` is no borrow: `t` is awaited in place -- not moved out of its holder -- with no link, as before 3.4, so a coroutine that awaits a task it does not own names it as an lvalue. A chain that awaits a helper that spawns (`when_all`, `when_any`, a `coroutine_scope`, a timeout, `make_cancellable()`, `with_deadline()`, `make_shared_task()`) is not wholly its task's — the helpers are the scheduler's, destroyed by the reset — so the frames the reset destroyed never resume it -- a timeout's own timer still fires, a cancelled token still resumes it -- and its owner destroys it safely, the helper reclaiming no frame through a handle the reset left behind (3.4, Huly QB-1238; it reclaimed a frame of the next scheduler that the pool had placed at that address). A connect driven by hand resumes the same way: the tcp connector's three awaiters cache no scheduler since 3.4, and resume through the one current at the completion (Huly QB-1234; they resumed through the scheduler cached at their suspension, which the reset had freed).
<!-- src: qb/src/qb/io/async/coroutine/scheduler.h (destroy_all_suspended, registration_scheduler); qb/src/qb/io/async/listener.h (reset_coro_scheduler); qb/src/qb/io/async/coroutine/awaiter.h (awaiter_base::on_event_ready / unregister_suspended / unschedule); qb/src/qb/io/async/coroutine/channel.h (the timed waits' destructors) -->

<!-- src: qb/src/qb/io/async/coroutine/scheduler.h (~CoroutineScheduler and its decision log, must_abandon, destroy_everything_owned, abandon_everything, recycle), task.h (coroutine_abandon_reason, report_abandoned_coroutine_frames, abandoned_coroutine_frames_total), qb/src/qb/io/logger.cpp (the line) -->

> **What outlives a thread's listener.** `listener::current` is a thread_local: at a thread's exit, and on the main thread at `std::exit()` or the return from `main`, it is destroyed -- with every coroutine its scheduler owns, while its loop lives -- BEFORE the objects with static storage and the thread_locals built before it. What their destructors then ask of qb-io follows one rule, read on a per-thread record that outlives the listener (3.4, Huly QB-1246). A **hand-over is dropped**: a wake (a `channel` with static storage closed at exit wakes nobody -- since 3.3.0 it rebuilt a scheduler inside the destroyed listener), a module's completion, a completed frame, a cleanup (`when_any` reclaiming a branch, a timeout its runner), a `defer()` (the callback is destroyed, never run), the registration an io object releases (`listener::release()`). A **coroutine frame destroyed there** -- a `task` with static storage parked on `sleep()`, a socket wait, `recv_for()`, a timeout, `when_any` -- stops its watcher without touching the freed loop: the loop detached every watcher still on it when it was destroyed, the thread's loop and a temporary `listener`'s alike. A **request that needs the loop or the scheduler stops the process** on one line that names it, `qb: <request> was requested after that thread's event loop (listener::current) was destroyed -- nothing can run on that thread any more`: a coroutine resumed there that suspends, yields or spawns, `coro_scheduler()`, `listener::current.loop()`, a new io object or `async::callback`, `async::run()`. A **query answers "nothing"** (`has_coro_scheduler()` false, `size()` zero). Until 3.4 these were a crash in the freed loop, a heap-use-after-free at exit, or a read of a destroyed object nothing reported. The three members a core calls on every pass -- `run()`, `has_work()`, `nb_invoked_event()` -- carry no test; in an AddressSanitizer build the destroyed listener is poisoned, so the sanitize lane reports a late touch of them (clang and MSVC at every optimisation level, g++ at `-O0`). Keep qb-io objects out of static storage where you can; one that is there is destroyed safely. An object that owns a watcher -- an io object, a timer, a timeout, anything built on `event::base` -- may only be DESTROYED or DISCONNECTED after its thread's listener, never used otherwise. `disconnect()` and `disconnect_now()` are what the destructor of a module's client calls, so what a client with static storage runs at exit: there they feed no event to the loop that is gone -- until 3.4 that was a write into freed memory at every such exit -- and the connection `disconnect_now()` ends is closed in the call, its FIN sent, instead of being handed to a loop nothing runs any more. Starting or restarting a watcher there (`start()`, `setTimeout()` from the destructor of an object with static storage) still reads the loop that is gone, and no door guards it, because a test on every watcher start would be paid by every timer of every program. The QUIC endpoint, which its destructor closes, starts none: `close()` holds the endpoint's timer aside while its backend closes.
<!-- src: qb/src/qb/io/async/coroutine/scheduler.h (detail::thread_loop_t, refuse_after_thread_loop, schedule_via_current, resume_via_current, defer_frame_destruction, detail::cleanup_scheduler); qb/src/qb/io/async/listener.h (the note on `current`, _require_loop, release, defer, the definition of `current` and detail::listener_poisoner); qb/src/qb/io/async/listener.cpp (detail::refuse_after_thread_loop); qb/src/qb/ev/ev.c (watchers_detach) -->

## Compiler note — by-value parameters under clang older than 22

A parameter taken by value is copied into the coroutine frame, which is what makes it safe (above). Clang before 22 lays that copy out wrong in one precise case. On an ABI that passes a large trivially copyable argument `byval` — x86-64 System V, so Linux and Intel macOS — when the body never *writes* the parameter, the optimiser folds the copy back into the caller's argument slot, and the coroutine pass then spills that slot into the frame at the natural alignment of the LLVM struct type (8 bytes) while every read keeps the C++ alignment (64 for a `qb::Event`). The first aligned vector copy out of the slot faults whenever the slot's frame offset is not a multiple of the vector width: a crash that appears or vanishes with the frame layout, at `-O2` and above only, and that `-O0`, ASan and UBSan do not show (LLVM issue 159571, fixed by pull request 159765 in LLVM 22, backported to no earlier branch). GCC and MSVC build parameter copies as frame members with their own alignment; under clang-cl the Windows ABI passes such arguments by reference, so the defect cannot trigger there.

`qb::io::async::pin_frame_copy(param)` is the shield: a memory-operand asm barrier that makes the copy a written, escaped object, so the optimiser keeps it and the frame lays it out at its declared alignment. The asm emits no instruction; the copy costs what the spill cost, plus one 64-byte stack copy the optimiser used to forward when a pattern hands the request to an inner coroutine — and the call is a no-op everywhere but clang on a `byval` ABI. Every `qb::ask*` pattern coroutine opens with it on its request (`qb::ask` itself is an awaitable, not a coroutine, since 3.2); a coroutine of yours that takes an event by value and does not assign to it before its first `co_await` should do the same while it has to build with an older clang.

```cpp
// src: derived from qb/src/qb/io/async/coroutine/utils.h:404 (pin_frame_copy), qb/src/qb/core/patterns/resilience.h:591-592 (ask_guarded)
struct Order  : qb::Event { int amount{0}; };   // every qb::Event is 64-byte aligned
struct Placed : qb::Event { int amount{0}; explicit Placed(int a) : amount(a) {} };

qb::io::async::task<void> place(qb::ScopedCoroContext ctx, qb::ActorId book, Order order) {
    qb::io::async::pin_frame_copy(order);          // first statement: the copy stays a frame member at alignof(Order)
    co_await ctx.sleep(std::chrono::milliseconds{10});
    ctx.push_to<Placed>(book, order.amount);       // read after the suspension: the copy the frame holds
}
```
<!-- src: qb/src/qb/io/async/coroutine/utils.h:404 (pin_frame_copy); qb/src/qb/core/patterns/request.h:286 (pin_frame_copy), resilience.h:500 (pin_frame_copy), :592 (pin_frame_copy), scatter.h:60 (pin_frame_copy), streaming.h:334 (pin_frame_copy) -->

## Compiler note — an `await_suspend` that throws under MSVC

When `await_suspend` throws, the exception is the coroutine's: it leaves the `co_await`, and every object constructed before it is destroyed. MSVC 19.51, optimising, gets this wrong where that `await_suspend` returns `void`: as it unwinds, it can destroy objects declared after the `co_await`, which nothing has constructed — an access violation for a `std::string` or a `std::shared_ptr`, and only for some coroutines, by what they hold. GCC, Clang and clang-cl are right, and so is MSVC in a debug build and for an `await_suspend` that returns `bool` or a `coroutine_handle<>` (Huly QB-1284).

Returning `true` means what `void` means: the coroutine stays suspended. So every awaiter of qb and of the modules that can throw returns `bool` (3.4), and an awaitable of your own that is built with MSVC should do the same:

```cpp
struct my_wait {
    bool await_ready() const noexcept { return false; }
    bool await_suspend(std::coroutine_handle<> h) { // not void: start() may throw
        qb::io::async::track_suspension(h, "my wait");
        start(h);
        return true;
    }
    void await_resume() noexcept {}
};
```

`awaiter_base::await_suspend` is a virtual `void` function and stays one, for the programs that derive from it. A class that does, and whose override can throw, gives `co_await` a better match beside the override, as `timer_awaiter`, `socket_awaiter`, `async_awaiter` and `offload_awaiter` do: `template <typename Promise> bool await_suspend(std::coroutine_handle<Promise> h)`, which calls the override and returns `true`. `scripts/check-awaiter-return.py` holds qb, the modules and the examples to the rule.
<!-- src: qb/src/qb/io/async/coroutine/awaiter.h:162 (await_suspend), :413-418 (await_suspend); qb/src/qb/io/async/coroutine/offload.h (offload_awaiter) -->

## Seeing what a coroutine waits on

A coroutine that never resumes says nothing: it holds its frame and waits, and nothing in the program fails.
`CoroutineScheduler::dump()` (3.3) lists the coroutines parked on the calling thread — the roots the scheduler
owns, by the name each was spawned with, and, with suspension tracking on, what each one waits on, for how long,
and the coroutine it awaits — the longest waits first.

```cpp
auto &sched = qb::io::async::coro_scheduler();
sched.set_suspension_tracking(true);          // this thread only; off by default
sched.spawn("refresh-cache", refresh_cache()); // a name the dump reports while the frame lives
// ... later, on the same thread
sched.dump(std::cerr);
```

```text
coroutines parked: 2 (tracking on)
  "refresh-cache" 0x5813a7ef78c0 task 12.4 s -> 0x5813a7ef5380 pgsql 12.4 s
```

The written form puts each root on one line, followed by the chain of coroutines it awaits down to the one that
is actually parked; `dump()` returns the same as `std::vector<parked_coroutine>` — `frame`, `name`, `kind`, `age`,
`waits_on`, `root`. Inside an actor, name the coroutine at spawn — `spawn("name", fn)`, `spawn_detached("name", fn)`
— and dump the core's scheduler, `qb::io::async::listener::current.coro_scheduler()`, from a handler.

| | Tracking off (the default) | Tracking on |
|---|---|---|
| A suspension costs | one load of a process-wide count and one branch while no thread tracks — names or not — no thread-local access, no clock, nothing in the frame | a record: kind, the CPU counter, the awaited frame; a task's or generator's hand-over takes one more hop, through the thread's recorder coroutine; frame allocation does not register waits |
| A frame's destruction costs | the same while no thread tracks or names; one thread-local read while one does | the erasure of its record (a hash lookup) |
| The dump lists | the roots, by name, and the coroutines parked on a loop watcher (`"watcher"`) | every coroutine parked on a labelled awaiter, with its age, chained through the tasks and generators it awaits |

Every awaiter of qb and of the modules labels its suspension in `await_suspend` — first thing, or, for a task or
generator that transfers directly to another coroutine, last, just before it hands it over. This records the new wait
on every compiler, independently of when the awaited task was allocated. On GCC and Clang the global gate remains
inline, while the thread-local check and recording live in cold helpers. The frame allocator has no tracking registry.

| Kind | Waits on | Header |
|---|---|---|
| `task` | the coroutine it `co_await`s (`waits_on`) | `task.h` |
| `sleep`, `io`, `async`, `offload` | a timer, a socket, a callback bridge, a pool thread | `awaiter.h`, `offload.h` |
| `semaphore`, `mutex`, `read lock`, `write lock`, `barrier`, `event`, `latch` | a synchronisation primitive | `sync.h` |
| `channel send`, `channel recv`, `channel select` | a channel | `channel.h` |
| `when_all`, `when_any`, `timeout`, `scope join`, `shared task` | its children, a deadline, a shared result | `combinators.h`, `scope.h`, `shared_task.h` |
| `cancellation`, `yield`, `cancellable`, `sleep`, `deadline` | the cancellation primitives | `cancellation.h` |
| `generator next`, `generator yield` | the producer it pulls from (`waits_on`), the consumer's next pull | `generator.h` |
| `connect` | a TCP connect | `tcp/connector.h` |
| `ask`, `ask quorum`, `ask stream`, `require`, `actor ready` | an actor's answer, a discovery, an activation | qb-core |
| `http`, `pgsql`, `pgsql connect`, `redis`, `redis connect` | a request, a query, a command, a connect | qbm-http, qbm-pgsql, qbm-redis |

What to know before reading a dump:

- **It is per thread.** Tracking, records and the dump belong to the thread that runs the coroutines; call them
  there. Turning tracking on records the suspensions from then on, and turning it off drops every record.
- **A coroutine awaiting a task records its new await**, replacing its previous wait; its age counts from that
  hand-over. A task created before tracking was enabled is covered when it is subsequently awaited with tracking on.
- **A record is the coroutine's LAST labelled suspension.** A coroutine already in the ready queue still shows the
  wait it is leaving. An awaitable of your own labels itself with `qb::io::async::track_suspension(h, "kind")` as
  the first statement of its `await_suspend` — `kind` must outlive the wait; a literal — or the coroutine parked on
  it keeps the record of its previous wait, ageing. `scripts/check-awaiter-tracking.py` holds every awaiter of qb
  and of the modules to that rule.
- **A record goes with its frame.** A cancelled, completed or destroyed coroutine leaves the dump, and so does its
  name; a completed root waiting for the end-of-pass drain is not listed.
- **A name costs while it lives.** Names do not need tracking, but while a named coroutine lives on a thread, every
  coroutine frame destroyed there is looked up in the name table (a hash lookup), and every frame destroyed on
  another thread reads a thread-local flag. Suspensions pay nothing for names, and a program that names nothing
  pays nothing for them: the test is the one the promise destructor already makes for the records.
- `dump()` allocates and sorts the parked coroutines: a diagnostic, not a hot-path call.

<!-- src: qb/src/qb/io/async/coroutine/scheduler.h:579 (parked_coroutine), :994/:1001 (spawn with a name), :1016/:1020 (set_suspension_tracking/suspension_tracking), :1030/:1034 (dump/dump to a stream); qb/src/qb/io/async/coroutine/tracking.h:127 (the branch), :209 (track_suspension for your own awaitable); qb/src/qb/io/async/coroutine/tracking.cpp:364-365 (longest waits first); qb/src/qb/core/Actor.h:1561/:1565 (spawn/spawn_detached with a name) -->

## Debug tracing

Each macro is a compile-time flag (`-DQB_DEBUG_CORO_LIFECYCLE=1`); when set it emits trace output to `stderr`.

| Macro | What it traces | Source |
|---|---|---|
| `QB_DEBUG_COROUTINES` | `task<T>` promise lifecycle, awaiter `on_event_ready`, timer fire | `task.h:97-101`, `awaiter.h:230` |
| `QB_DEBUG_SCOPE` | `coroutine_scope` spawn / join / completion | `scope.h:43` |
| `QB_DEBUG_CORO_LIFECYCLE` | `CoroutineScheduler` teardown, suspended-count traces | `scheduler.h:60-61` |
| `QB_DEBUG_AGEN` | `async_generator` yield / next / suspend flow | `generator.h:36-38` |

`QB_DEBUG_SCOPE` and `QB_DEBUG_CORO_LIFECYCLE` share the scheduler trace channel.
<!-- src: qb/src/qb/io/async/coroutine/{task.h:97, awaiter.h:230, scope.h:43, scheduler.h:60-61, generator.h:36-38} -->

## Header reference

| Header | Key exports |
|---|---|
| `coroutine/task.h` | `task<T>` — primary coroutine return type |
| `coroutine/shared_task.h` | `shared_task<T>`, `make_shared_task` — multi-consumer result |
| `coroutine/scheduler.h` | `CoroutineScheduler`, `schedule_via_current`, `parked_coroutine` |
| `coroutine/tracking.h` | `track_suspension` — label an awaitable of your own for `CoroutineScheduler::dump()` |
| `coroutine/awaiter.h` | `awaiter_base`, `timer_awaiter`, `socket_awaiter`, `async_awaiter<T>` |
| `coroutine/utils.h` | `sleep`, `wait_readable` / `wait_writable` / `wait_for_io`, `coro_scheduler`, `run_for`, `run_sync` |
| `coroutine/offload.h` | `offload`, `offload_awaiter<R>`, `set_offload_threads`, `current_offload_stats`, `offload_stats` |
| `coroutine/combinators.h` | `when_all`, `when_any`, `race`, `coro_with_timeout`, `timeout_error`, `when_any_result` |
| `coroutine/cancellation.h` | `cancellation_token`, `cancelled_error`, `check_cancelled`, `yield_or_cancel`, `make_cancellable`, `cancellable_sleep`, `with_deadline` |
| `coroutine/sync.h` | `semaphore`, `async_mutex`, `async_rw_lock`, `barrier`, `async_event`, `async_latch`, `with_semaphore`, `with_lock` |
| `coroutine/channel.h` | `channel<T>`, `channel_closed`, `select`, `make_channel`, `make_pipeline`, `transform`, `filter`, `collect` |
| `coroutine/scope.h` | `coroutine_scope`, `joining_scope` / `cancelling_scope` / `detaching_scope`, `with_scope`, `parallel`, `parallel_map`, `repeat_while` |
| `coroutine/generator.h` | `generator<T>`, `async_generator<T>`, `range`, `iota`, `from_range`, `repeat` / `repeat_n`, `concat`; lazy `take` / `skip` / `map` / `filter`; terminal `for_each` / `reduce` / `collect_to_vector`; eager `map_to_vector` / `filter_to_vector` |
| `coroutine/stream.h` | `async_stream<T>`, `range_stream`, `interval`, `merge_streams`, `zip`, `timer`, `repeat_value`, `from_generator` |
| `coroutine/retry.h` | `retry_policy`, `backoff_strategy`, `retry_exhausted`, `with_retry`, `with_retry_until`, `make_retryable`, predefined policies |
| `coroutine.h` | umbrella include for everything above |
<!-- src: qb/src/qb/io/async/coroutine.h (include list) and each cited header -->

## Retry policies

`coroutine/retry.h` wraps a task factory with backoff-driven retries.

```cpp
// src: derived from qb/src/qb/io/async/coroutine/retry.h
#include <qb/io/async/coroutine.h>
using namespace qb::io::async;
using namespace std::chrono_literals;

retry_policy policy {
    .max_attempts = 5,
    .base_delay   = 100ms,
    .max_delay    = 30s,
    .strategy     = backoff_strategy::exponential_jitter,
    .is_retryable = [](const std::exception& e) { return is_transient(e); },
    .on_retry     = [](std::size_t attempt, const std::exception& e) { log_retry(attempt, e); },
};

// Retry until the task succeeds (or attempts are exhausted → retry_exhausted)
int result = co_await with_retry(
    []() -> task<int> { co_return co_await fetch(); }, policy);

// Retry until a success predicate over the result holds
std::string status = co_await with_retry_until(
    []() -> task<std::string> { co_return co_await get_status(); },
    [](const std::string& s)  { return s == "ready"; },
    policy);

// Bind a factory + policy into a reusable retrying callable
auto retryable = make_retryable([]() -> task<int> { co_return co_await fetch(); }, policy);
int again = co_await retryable();
```

`retry_policy` defaults: `max_attempts = 3`, `base_delay = 100ms`, `max_delay = 30000ms`, `strategy = backoff_strategy::exponential`. `on_retry` has signature `void(std::size_t attempt, const std::exception&)`. When all attempts fail, `with_retry` throws `retry_exhausted`. The predefined policies are: `transient_network_policy()` — 5 attempts, exponential-jitter backoff, retryable on common transient-error substrings; `idempotent_policy()` — 10 attempts, exponential-jitter, always retryable; `aggressive_retry_policy()` — 20 attempts, linear backoff, always retryable.
<!-- src: qb/src/qb/io/async/coroutine/retry.h:85-97 (retry_policy defaults, on_retry signature), :219 (with_retry), :350 (with_retry_until), :418 (make_retryable), :45 (retry_exhausted), :428/:446/:460 (predefined policies) -->

## See also

- [The async runtime](./async_system.md) — the loop turn this layer is drained by, the bounded coroutine drain, and the `run_sync` rule.
- [What has no coroutine form](./gaps.md) — accept, QUIC, signals, file I/O and DNS, with the structural reason for each.
- [Transports](./transports.md) — the callback stack `wait_readable` sits underneath.
- [Protocols](./protocols.md) — the framing contract that turns bytes into the messages a session handler receives.
- [Async, lifecycle, and allocation invariants](../7_reference/io_invariants.md) — the scheduler and awaiter guarantees in reference form.
