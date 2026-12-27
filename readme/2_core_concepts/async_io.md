# The asynchronous I/O model

> **Audience:** Adopter · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported)

How qb runs network and filesystem work without blocking a thread: a single-threaded, libev-backed event loop that dispatches readiness to `on()` handlers, plus a coroutine layer for code that prefers `co_await` over callbacks.

**Prerequisites:** [The actor model](./actor_model.md), [The event system](./event_system.md) — **See also:** [qb-io: the asynchronous system](../3_qb_io/async_system.md), [qb-io: coroutines](../3_qb_io/coroutines.md), [qb-io: transports](../3_qb_io/transports.md)

## Summary

`qb-io` is a non-blocking I/O runtime. Instead of dedicating a thread to each connection and letting it wait for data, qb registers interest in an operation with the operating system, returns immediately, and resumes work only when the kernel reports readiness. One thread can therefore drive many concurrent connections.

The runtime exposes two complementary programming models over the same loop:

- **Readiness callbacks** — you derive from a CRTP base (`qb::io::async::io`, `input`, `output`, `with_timeout`, …) and implement `on(...)` handlers. The loop calls them when the watched file descriptor or timer becomes ready.
- **Coroutines** — you write linear `co_await` code (`qb::io::async::sleep`, `wait_readable`, `task<T>`, channels, …) that suspends and resumes on the same loop, with no explicit callbacks.

Both models run on the thread-local `qb::io::async::listener`. Under `qb-core`, every `VirtualCore` owns one listener and drives it as part of its actor cycle, so actor code never calls the loop directly.

## Concepts

### The non-blocking principle

A blocking read parks the calling thread until data arrives. Under concurrency this wastes threads and CPU. qb inverts the flow:

1. **Initiate.** Code requests an operation — for example, `start()` on an I/O component begins watching a socket for read readiness.
2. **Register interest.** The runtime registers a libev watcher with the thread-local listener, which in turn arms the kernel readiness primitive (epoll on Linux, kqueue on the BSDs and macOS, wepoll/IOCP on Windows — selected by libev's `EVFLAG_AUTO`).
3. **Return immediately.** The calling thread does not wait. It returns to the event loop and processes other events.
4. **Notify.** When the operation can proceed without blocking, the kernel notifies the listener.
5. **Dispatch.** The listener routes the notification to the registered handler — an `on(...)` method on your component, or the resumption of a suspended coroutine.

The unit of "work" is therefore an `on()` handler invocation or a coroutine resumption, not a thread.

### The event loop: `qb::io::async::listener`

The loop is owned by `qb::io::async::listener` (`qb/io/async/listener.h`).

- **Engine.** It wraps [libev](http://software.schmorp.de/pkg/libev.html). The loop is constructed with `EVFLAG_AUTO`, so libev picks the best backend for the platform.
- **Thread-local.** Each thread has exactly one listener, reachable as `qb::io::async::listener::current` (a `thread_local static` member). I/O objects bind to the listener of the thread that constructs them and must not be shared across threads. Under `qb-core`, each `VirtualCore` has its own listener.
- **A loop built on first use.** `listener::current` builds its event loop the first time something needs one -- an event registered, a coroutine that sleeps or waits on a socket, `loop()`, a park -- never before: a thread that uses nothing of qb builds no loop, on any platform (3.4, Huly QB-1246; MSVC constructs every thread_local of a module at each thread's start, and until 3.4 that was an event loop per thread). `has_work()`, `run()`, `defer()` and `clear()` need none. A `listener` you construct yourself builds its loop in its constructor.
- **Watcher registry.** The listener registers and unregisters libev watchers (`registerEvent` / `unregisterEvent`), tracks them in an intrusive list, and uses a per-watcher-type thread-local freelist so a steady-state workload registers and frees watchers without allocating.
- **Dispatch.** When a watcher fires, the listener updates the wrapper's triggered-flags field and calls the handler's `on(SpecificEvent&)` method. If the handler exposes `is_alive()`, the listener checks it first and skips the call on a dead object.

```mermaid
flowchart TB
    T["VirtualCore worker thread"] --> B
    subgraph B["each loop iteration · single-threaded · interleaved"]
        direction LR
        B1["process actor events<br/>one on() at a time"] --- B2["libev polls ready<br/>I/O · timers · signals"] --- B3["dispatch watchers →<br/>on(SpecificEvent&)<br/>(skipped if !is_alive())"]
    end
    B --> C{"last actor gone?"}
    C -- no --> B
    C -- yes --> D["loop exits · teardown"]
```

> **Windows note.** libev's epoll backend on Windows is wepoll (IOCP-based). Keep the whole loop lifecycle — registration, `run()`, and teardown — on a single thread per listener; do not close a loop or its handle from another thread while it is running.

### Driving the loop: who calls `run()`?

The loop only makes progress while it is being run.

- **Under `qb-core` (actors).** You do **not** call the loop manually. Each `VirtualCore` runs its listener as part of its main cycle, interleaving actor message processing with I/O dispatch. Components and coroutines created from actor code are serviced automatically.
- **Standalone `qb-io`.** When you use `qb-io` without the actor engine, you drive the loop yourself. Call `qb::io::async::init()` once per thread to make the thread-local listener available (it is a no-op safety hook; the listener self-initializes), then pump events with one of:

| Free function | Behavior |
| --- | --- |
| `run(int flag = 0)` | Runs `listener::current.run(flag)`; returns the number of events invoked. `flag` is a libev run flag. |
| `run_once()` | Equivalent to `run(EVRUN_ONCE)`: waits for and processes one event block, without waiting when something is ready to run already. |
| `run_until(bool const &status)` | Repeatedly runs `run(EVRUN_NOWAIT)` while `status` is `true`. |
| `break_parent()` | Requests the current thread's loop to break out of its `run()` cycle. |

With the default `flag == 0`, the loop blocks until `break_parent()` is called or nothing is left to wait for. `EVRUN_NOWAIT` checks once and returns; `EVRUN_ONCE` waits for and processes one block of events.

These functions throw `std::logic_error` when called from inside a **coroutine body**, which by construction runs under the scheduler's ready-drain. They do **not** throw from a plain actor event handler, which runs *after* the drain has returned — there the call simply blocks the `VirtualCore`, with no diagnostic at all. [The async runtime](../3_qb_io/async_system.md#run_sync-and-run_for-block-the-calling-thread) owns that distinction and the scope test that follows from it. (See the pitfalls below for `run_once` and timerfd.)

> Both of these — the readiness model and the loop-driving functions — are owned by the qb-io reference. This page introduces them; [qb-io: the asynchronous system](../3_qb_io/async_system.md) is the full treatment.

### The CRTP I/O bases

The callback model is built from a small family of CRTP templates in `qb/io/async/io.h`. Each binds one libev watcher to your derived class and dispatches readiness to your `on()` methods. The shared root is:

```cpp
template <typename _Derived, typename _EV_EVENT>
class base; // registers _EV_EVENT with listener::current on construct, unregisters on destruct
```

Built on `base`:

| Class | Watcher | Role |
| --- | --- | --- |
| `qb::io::async::input<_Derived>` | `event::io` | Read side: drives non-blocking reads through a protocol. |
| `qb::io::async::output<_Derived>` | `event::io` | Write side: buffers outgoing data and flushes on write readiness. |
| `qb::io::async::io<_Derived>` | `event::io` (single) | Bidirectional: combines `input` and `output` over one watcher. |
| `qb::io::async::with_timeout<_Derived>` | `event::timer` | Inactivity / interval timer (see below). |
| `qb::io::async::file_watcher<_Derived>`, `directory_watcher<_Derived>` | `event::file` (`ev::stat`) | Filesystem attribute change watching. |

You rarely instantiate these directly. The `qb::io::use<_Derived>` helper (`qb/io/async.h`) exposes them through declarative aliases — `use<T>::tcp::client<>`, `use<T>::tcp::server<S>`, `use<T>::udp::client`, `use<T>::io<>`, and so on — which wire the correct transport and base together. The transports themselves are documented in [qb-io: transports](../3_qb_io/transports.md).

#### Lifecycle of an `io` component

`qb::io::async::io<_Derived>` is the workhorse. A derived class supplies a transport (a socket) and a protocol (the wire framing), then drives the component:

- `start()` — sets the transport non-blocking and arms the watcher for `EV_READ`; resets the disconnection reason and system-error state. Call it after `connect()` or `accept()`.
- `publish(args...)` / `operator<<` — append to the output buffer and arm `EV_WRITE`; the loop flushes when the socket is writable. `publish` enforces the configured maximum write-buffer size and disconnects with `buffer_overflow` if it is exceeded. `operator<<` publishes one operand and returns the component, so every operand of `*this << a << b` passes that check (since 3.3); `publish` returns the raw output buffer, which checks nothing.
- `disconnect(int reason = 1)` / `disconnect(event::disconnect_reason)` — request a graceful shutdown. The reason is recorded and the loop runs the cleanup path on the next dispatch.
- `close_after_deliver()` — flush all pending output, then disconnect. A session a server accepted disconnects *after its peer*: once the output is delivered it shuts its sending side down and reads and drops what the peer still sends until the peer closes or `linger()` elapses (2 s by default, `set_linger()`; zero closes at once) — closing a socket with unread input resets the peer, and on Windows the reset drops the answer it has not read yet (since 3.3, Huly QB-1089). It is the call that lets a peer that is STILL SENDING read the answer; `disconnect()` is the abort.
- `stop()` — pause the watcher without running disconnection cleanup, so the component can be restarted with `start()`.
- `close()`, or `transport().close()` — the transport's own calls, which close the descriptor at once: what is queued is dropped. Made in one of the object's handlers -- `on(message)`, `on(pending_read)`, `on(eof)`, `on(pending_write)`, `on(eos)`, its `with_timeout` timer --, they end the object when that handler returns, as `disconnect()` does: `on(event::disconnected&&)` once, with `user_initiated` unless a `disconnect()` gave another reason, the watcher stopped, a session given back to its server (since 3.4, Huly QB-1424). No other handler is called before, a message that waits behind included. An object on two io bases, an `input<>` and an `output<>` over one socket, is told on each, as it is told any other end. Not an object that handler stopped, which is told nothing, nor one it connected and started again. Made from anywhere else -- an actor's event, another object's handler -- they tell the component nothing: call `disconnect()` there.

When a read or write fails, or `disconnect()` is requested, the component calls `dispose()` exactly once -- but for what concerns ONE datagram: a datagram a UDP object's read drops, or a send the system refuses for its datagram, ends nothing (`qb::io::ErrDatagramDropped`, since 3.4, Huly QB-1284), nor does one its protocol refuses (since 3.4, Huly QB-1381). `dispose()` invokes `on(event::disconnected&&)` (carrying the reason and, on error, the system errno) if the derived class implements it, then either notifies the owning server (for accepted sessions) or stops the watcher, ends the transport and fires `on(event::dispose&&)` (for standalone clients and acceptors). The transport is ended after `on(event::disconnected&&)`, which still sees it as the connection left it: closed when the peer's EOF or a socket error ended the connection; when the component ended it, its descriptor is given to the thread's loop, which shuts the sending side down -- the peer reads EOF once everything queued has left, and nothing is reset -- reads and drops what the peer still sends, and closes it after the peer, within `linger()` (2 s by default). Either way a stream connection's `transport().is_open()` is false in `on(event::dispose&&)`; an acceptor that ended itself keeps its listening socket, and a datagram object that ended itself its socket, as it is -- one whose socket a socket error or its loop's kill refused for good closes it, whoever ended the object (a handler that answered, then called `disconnect()`; a `close_after_deliver()` drain) -- one limit: a `disconnect()` that comes while a kill is pending merges with it, and the kill is not seen (the CHANGELOG) --, shut down first as every close (since 3.4, Huly QB-1284). Before 3.3 the transport was left as it was until the object connected again or was destroyed: the peer of a `disconnect()` never saw EOF (Huly QB-1060); in 3.3 the half-closed descriptor stayed in the object, and a peer that kept writing blocked for ever (Huly QB-1270).

### Timers: `with_timeout`

`qb::io::async::with_timeout<_Derived>` adds an `event::timer` to a class for inactivity deadlines and recurring ticks.

- **Construct.** `with_timeout(qb::duration timeout = std::chrono::seconds(3))` sets and starts the initial timer. A timeout of `0` or less leaves it disabled.
- **Handle.** Implement `on(qb::io::async::event::timer const&)`; the base calls it when the deadline elapses with no intervening activity.
- **Reset.** `updateTimeout()` records a reading of the loop's clock (`ev_clock_now()`) as the last activity, deferring the deadline.
- **Reconfigure.** `setTimeout(qb::duration)` changes the interval and restarts the timer; pass `qb::duration::zero()` to disable it.
- **Inspect.** `getTimeout()` returns the configured interval as a `qb::duration`.

All durations are `qb::duration` (a `std::chrono::nanoseconds` span); the literals from `<chrono>` work directly.

```cpp
// src: qb/tests/io/system/async/timer-timeout.cpp (adapted from TimerHandler)
#include <qb/io/async.h>
#include <chrono>

using namespace std::chrono_literals;

// Fires on(event::timer) once the configured interval elapses without an
// updateTimeout() call. updateTimeout() defers the deadline; setTimeout(0)
// disables it.
class InactivityWatch : public qb::io::async::with_timeout<InactivityWatch> {
public:
    explicit InactivityWatch(qb::duration timeout = 60s)
        : with_timeout(timeout) {}

    void on_activity() { updateTimeout(); }   // call on each client interaction

    void on(qb::io::async::event::timer const &) {
        // No activity within the window — react (close the session, log, …).
    }
};
```

### Scheduling a one-shot callback: `qb::io::async::callback`

`qb::io::async::callback` (`qb/io/async/io.h`) schedules a callable on the loop of the *calling thread*. There are two overloads, and their behavior differs in a way worth stating precisely:

```cpp
template <typename _Func>
void callback(_Func &&func);                               // (1) runs func() inline, now

template <typename _Func, typename Rep, typename Period>
void callback(_Func &&func, std::chrono::duration<Rep, Period> timeout); // (2)
```

- **Overload (1), no delay.** `func()` runs **immediately and synchronously**, on the calling stack. It is not deferred to a later loop iteration.
- **Overload (2), with a delay.** If `timeout <= 0`, `func()` runs immediately and synchronously, as in (1). If `timeout > 0`, the call heap-allocates a self-deleting timer that fires `func()` after the delay on the next eligible loop iteration, then deletes itself. The loop's monotonic clock is refreshed before arming, so the requested delay holds even if the calling thread was idle outside the loop.

The self-deleting timer uses a thread-local freelist, so a steady stream of delayed callbacks reuses storage rather than churning the allocator.

```cpp
// src: qb/tests/io/system/async/callback-dispatch.cpp (CallbackScheduledExecution)
#include <qb/io/async.h>
#include <chrono>

using namespace std::chrono_literals;

// Standalone qb-io: drive the loop yourself.
qb::io::async::init();

bool fired = false;
// timeout > 0  ->  deferred; runs after ~250 ms on a later loop iteration.
qb::io::async::callback([&fired] { fired = true; }, 250ms);

while (!fired)
    qb::io::async::run(EVRUN_ONCE); // under qb-core the VirtualCore pumps this for you
```

> **Inside an actor.** Prefer having the callback send an event back to the actor rather than mutating actor state directly, and never schedule a *delayed* callback that captures the actor: it may fire after the actor is gone, and no guard inside it helps. Use `spawn` with `co_await ctx.sleep(d)`, or a `scoped_callback` held as a member. Because the no-delay overload runs synchronously, the actor is necessarily still alive at that point; the lifetime concern applies only to the delayed overload. See [Actors and asynchronous I/O](../5_core_io_integration/README.md) for the actor-side patterns.

For a cancellable, caller-owned timer that does not self-delete, use `qb::io::async::scoped_callback`, which returns a `std::unique_ptr` to a `ScopedTimeout`; destroying or calling `cancel()` on it stops a pending callback. This is documented with the timer family in [qb-io: the asynchronous system](../3_qb_io/async_system.md).

### Coroutines over the same loop

The callback model is not the only option. `qb-io` ships a C++20/23 coroutine runtime layered on the same listener (`qb/io/async/coroutine/`). Coroutine code reads top-to-bottom and suspends at `co_await` points instead of registering callbacks:

```cpp
// src: qb/src/qb/io/async/coroutine/utils.h (doc example)
#include <qb/io/async.h>
#include <chrono>

using namespace std::chrono_literals;

qb::io::async::task<void> poll_once(int fd) {
    co_await qb::io::async::wait_readable(fd); // suspend until fd has data
    // ... read here ...
    co_await qb::io::async::sleep(100ms);      // suspend without burning the thread
    co_return;
}
```

A `co_await` suspends the coroutine and registers a watcher with the same listener; the worker thread stays free to run other actors and coroutines until the awaited event fires, at which point the scheduler resumes the coroutine **on the same thread**, exactly where it left off:

```mermaid
sequenceDiagram
    participant Co as Coroutine
    participant Sched as coro_scheduler
    participant Ev as listener libev
    Co->>Ev: co_await wait_readable(fd)<br/>register watcher, suspend
    Note over Ev: thread is free —<br/>other actors / coroutines run
    Ev-->>Sched: fd readable → watcher fires
    Sched->>Co: resume on the same thread, past the co_await
    Note over Co: runs to the next<br/>co_await or co_return
```

Key entry points (`qb::io::async`):

- `sleep(qb::duration)` — suspend the coroutine for a duration. A non-positive duration is a cooperative yield (re-enqueued at the back of the ready queue, no kernel timer).
- `wait_readable(fd)` / `wait_writable(fd)` / `wait_for_io(fd, events)` — suspend until the descriptor is ready.
- `task<T>` — the move-only coroutine return type.
- `coro_scheduler()` — the current thread's `CoroutineScheduler`; `coro_scheduler().spawn(std::move(t))` runs a `task` detached.
- `run_for(qb::duration)` — drive the loop and the coroutine scheduler for a bounded window (standalone use).
- `run_sync(awaitable)` — block the current thread until an awaitable completes, returning its result; for bridging synchronous code (test setup, `main`) to coroutine APIs.

The scheduler is cooperative and single-threaded per listener: exactly one coroutine runs at a time, and another can only start at a `co_await` suspension point. That invariant gives the coroutine sync primitives (`async_mutex`, `semaphore`, channels) mutual exclusion without OS locks. The full coroutine surface — generators, channels, combinators (`when_all`/`when_any`), cancellation, structured concurrency — is covered in [qb-io: coroutines](../3_qb_io/coroutines.md).

Callbacks and coroutines coexist on one loop; `listener::run()` drains ready libev watchers and then runs ready coroutines in the same cycle -- at every iteration under a `run()` with no flag (since 3.4). Choose readiness callbacks for protocol-shaped, stream-of-messages I/O, and coroutines for sequential request/response logic that would otherwise fragment across callbacks.

### Asynchronous I/O event types

Components built on the CRTP bases receive I/O state changes as `qb::io::async::event::*` structs delivered to matching `on(EventType&&)` handlers. The standard set (`qb/io/async/event/`):

| Event | Meaning |
| --- | --- |
| `event::io` | Low-level read/write readiness on a watched descriptor (handled internally by the bases). |
| `event::timer` | A `with_timeout` deadline elapsed. |
| `event::file` | A watched file or directory's attributes changed (`file_watcher` / `directory_watcher`). |
| `event::signal` | An OS signal was delivered. |
| `event::disconnected` | The connection closed or was lost; carries a `reason` and, on error, a `std::error_code`. |
| `event::input_drained` (alias `event::eof`) | The protocol parsed every complete message and the input buffer is now empty (`pendingRead() == 0`). Not an end-of-stream notification — the connection may still be open. |
| `event::eos` | All buffered output was written to the transport. |
| `event::pending_read` / `event::pending_write` | Bytes remain in the input / output buffer after the current pass (`pending_read` carries the leftover byte count). |
| `event::dispose` | Final cleanup hook before a standalone component is torn down. |
| `event::handshake` | A TLS/transport handshake completed. |

Disconnection reasons are typed by `qb::io::async::event::disconnect_reason` (`qb/io/async/event/disconnected.h`), whose underlying type is `int` so raw integer codes remain interchangeable:

| Reason | Value | Cause |
| --- | --- | --- |
| `peer_closed` | `0` | Normal shutdown — peer closed, or we closed cleanly. |
| `user_initiated` | `1` | Explicit `disconnect()` from user code (the default), or a handler that closed its object's transport itself. |
| `protocol_error` | `-1` | The protocol marked itself `not_ok()`, in a handler or outside one, or there is none left. A datagram object drops the datagram its protocol refuses and goes on. |
| `message_too_large` | `-2` | DoS guard: an incoming message exceeded `max_message_size()`. A datagram object drops that datagram and goes on. |
| `buffer_overflow` | `-3` | DoS guard: a read or write buffer exceeded its configured maximum. |
| `handler_error` | `-4` | An exception escaped one of the connection's handlers that qb-io dispatched -- `on(message)` through its protocol, `on(pending_read)`, `on(eof)`, `on(pending_write)`, `on(eos)`, its own `with_timeout` timer, its server's `on(Session&)` hook; logged with its `what()`, the connection ended as by a `disconnect()` with this reason (Huly QB-1283). A datagram object is not ended: it drops that datagram. |

Positive codes are available for application-specific use; the standard meaning of `0`/`1` shown above holds only at the qb-io transport layer, and a module may reassign them within its own context. (For example, `qbm-http`'s `DisconnectedReason` enum uses `0`–`5`: `ByUser = 0`, `ByTimeout = 1`, `ResponseTransmitted = 2`, `ServerError = 3`, `ByProtocolError = 4`, `Undefined = 5`.)

## Pitfalls

- **`callback(func)` with no delay is synchronous.** The single-argument overload, and the two-argument overload with a non-positive timeout, run `func()` immediately on the calling stack — they do not defer to a later loop iteration. Only `callback(func, timeout)` with a strictly positive `timeout` defers. Do not rely on the no-delay form to "yield" control back to the loop.
- **One listener per thread; never share I/O objects.** A component, timer, or coroutine binds to the listener of the thread that created it. Touching it from another thread corrupts the loop. To cross threads, send an event (under `qb-core`) or use a per-thread listener.
- **Do not re-enter the loop from a handler — and do not expect to be told.** From a coroutine body, `run()`, `run_once()`, `run_until()`, `run_for()` and `run_sync()` throw `std::logic_error`. From an actor event handler they throw nothing and freeze the `VirtualCore` instead; see [the rule](../3_qb_io/async_system.md#the-rule). Let the current dispatch return.
- **`run_once()` can block on idle `ev_io`-only loops when timerfd is enabled.** qb's bundled libev disables timerfd by default (the `QB_EV_USE_TIMERFD` CMake option defaults to `OFF` in `qb/src/qb/ev/CMakeLists.txt`). If you build with `-DQB_EV_USE_TIMERFD=ON`, then when there are only `ev_io` watchers and no heap timers, `EVRUN_ONCE` can block for libev's internal maximum wait time. In pump loops prefer `run_until(status)` or `run(EVRUN_NOWAIT)` regardless.
- **Never guard a dangling actor pointer by calling a method on it.** A loop-owned delayed `callback` may outlive the actor that scheduled it, and `is_alive()` itself dereferences the actor. Prefer an actor-owned `scoped_callback` whose handle is destroyed with the actor, or capture values such as its id and use a context that remains valid. The synchronous no-delay path is exempt because the actor cannot have been destroyed yet.

## See also

- [qb-io: the asynchronous system](../3_qb_io/async_system.md) — the full reference for the listener, timers, watchers, and the CRTP bases.
- [qb-io: coroutines](../3_qb_io/coroutines.md) — `task<T>`, channels, combinators, cancellation, and structured concurrency.
- [qb-io: transports](../3_qb_io/transports.md) — TCP/UDP/SSL/QUIC transports plugged into the CRTP bases.
- [qb-io: protocols](../3_qb_io/protocols.md) — defining wire framing with `AProtocol`.
- [The event system](./event_system.md) — actor-to-actor events (distinct from the I/O readiness events above).
- [Concurrency and parallelism](./concurrency.md) — how listeners map onto `VirtualCore` worker threads.
