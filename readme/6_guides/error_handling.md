# Error handling and resilience

> **Audience:** Adopter · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported)

How qb propagates, contains, and reports failure: the exception policy, the `VirtualCore` fail-stop boundary, death watch and supervision, asynchronous I/O error events, and the `async::callback` lifetime rules.

**Prerequisites:** [Getting started](./getting_started.md), [Core concepts](../2_core_concepts/README.md) — **See also:** [Core invariants](../7_reference/core_invariants.md), [I/O invariants](../7_reference/io_invariants.md), [The async system](../3_qb_io/async_system.md), [Resource management](./resource_management.md)

## Summary

qb does not implement an Erlang-style supervision tree. It gives you four things and expects you to compose the rest:

1. **Isolation.** Actors share no state, so a logic error in one actor cannot corrupt another actor's data.
2. **A fail-stop boundary.** An exception that escapes an actor handler is *not* caught per-actor. It unwinds the worker thread, stopping every actor on that `VirtualCore`. The engine records the failure; `qb::Main::hasError()` reports it after the run ends.
3. **Typed I/O error events.** Network and protocol failures arrive as `qb::io::async::event::disconnected`, not as exceptions.
4. **Death watch** (since 3.3). `watch()` any actor, on any core: one `qb::DownEvent` arrives once it is gone, after its destructor ran, whatever ended it.

Everything above that — restart, escalation, health checks — is built from ordinary actors and events, with `qb::Supervisor` shipping the restart strategies. This page documents the boundary precisely, then what you build on top of it.

The single most consequential rule: **an uncaught exception does not crash one actor — it stops the whole core.** Design handlers so that a throw is either impossible or caught locally.

## Concepts

### The exception policy

qb has no per-actor recovery. The worker loop (`VirtualCore::__workflow__`, `src/qb/core/VirtualCore.cpp`) dispatches events and `on(qb::LoopEvent const&)` ticks; an event-batch catch disposes the faulting event and the rest of an already-dequeued batch before rethrowing. `Main::start_thread` (`src/qb/core/Main.cpp`) catches that exception around the *entire* lifetime of the loop:

```cpp
// src: qb/src/qb/core/Main.cpp (Main::start_thread, abridged)
bool entered_workflow = false;
try {
    // ... initialise the core and its actors ...
    // ... startup barrier succeeded ...
    entered_workflow = true;
    core.__workflow__();                       // runs until all actors die
} catch (const std::exception &e) {
    QB_LOG_CRIT("Exception thrown on " << core << " what:" << e.what());
    params.sync_start.store(entered_workflow ? kRuntimeExceptionThrown : VirtualCore::Error::ExceptionThrown,
                            std::memory_order_release);
}
```

The consequence: when an `on(Event&)` handler or an `on(qb::LoopEvent const&)` throws and the actor does not catch it, the stack unwinds out of `__workflow__`, the worker thread of that `VirtualCore` exits, and **every actor pinned to that core stops** — no further events, no further `on(qb::LoopEvent const&)` ticks. The engine stores an internal runtime-error marker containing the `ExceptionThrown` bit, and `Main::hasError()` reports it.

This is a deliberate fail-stop design: a thrown exception signals that an invariant the actor relied on has been violated, and the runtime declines to keep running corrupt or half-initialized state. It is not a recovery mechanism. The handler-level corollary is below.

> **Note.** Both arms of the `start_thread` boundary are caught: `catch (const std::exception &)` logs `what()`, and a `catch (...)` beside it logs "Non-standard exception thrown". Both select the error by phase: a throw before `__workflow__` stores `ExceptionThrown`, while a runtime throw stores the distinct marker (`src/qb/core/Main.cpp:695-757`). A non-`std::exception` throw therefore does not escape this `noexcept` boundary and terminate the process. Prefer `std::exception` subtypes so the log can say *what* was thrown.

```mermaid
flowchart TD
    H["event handler / on(LoopEvent) throws"] --> UW["withdrawn event batch disposed when present<br/>stack unwinds out of VirtualCore::__workflow__"]
    UW --> SC["caught one level up in Main::start_thread"]
    SC --> FLAG["runtime error recorded<br/>worker thread exits → every actor on that core stops"]
    FLAG --> OBS["Main::hasError() reports it after the run"]
    OP["event constructor / pipe allocation throws inside push or send"] --> TERM["std::terminate — process aborts"]
```

### `noexcept` boundaries

Several framework operations are marked `noexcept` and therefore cannot signal failure by throwing. Their failure modes are different:

| Operation | Signature (excerpt) | Failure mode |
|---|---|---|
| `Actor::push<E>(dest, …)` | `_Event &push(ActorId const&, …) const noexcept` | On allocation failure under OOM, calls `std::terminate`. Does not throw. |
| `Actor::send<E>(dest, …)` | `void send(ActorId const&, …) const noexcept` | As above; unordered, best-effort variant. |
| `Actor::kill()` | `void kill() const noexcept` | Cannot fail; schedules removal. |
| `Actor::is_alive()` | `bool is_alive() const noexcept` | Cannot fail; queries liveness. |
| `Actor::on(KillEvent const&)` | `void on(KillEvent const&) noexcept` | The default kill path is `noexcept`. |
| `IProtocol::not_ok()` / `ok()` / `reset()` | all `noexcept` | `not_ok()`/`reset()` mutate state, `ok()` queries it; none can fail. |

Two practical rules follow. First, sending an event never throws, so you cannot use `try`/`catch` around `push()` to detect a bad destination — sending to a dead or nonexistent `ActorId` is dropped, not an error — the receiving core reports it as a **dead letter** (counted, logged, handed to its `DeadLetterHandler`), but the sender learns nothing (see [Failure modes at a glance](#failure-modes-at-a-glance) and [Dead letters](#dead-letters-what-reached-no-actor)). Second, the base `Actor::on(KillEvent const&)` is itself `noexcept`, but a derived handler registered for that event dispatches through a throwing trampoline and follows the core's fail-stop policy. A user function explicitly declared `noexcept` still calls `std::terminate` if it throws.

### Failure modes at a glance

| Failure | How it surfaces | Default behavior | Who observes it |
|---|---|---|---|
| Exception escapes a handler / `on(qb::LoopEvent const&)` | Stack unwind to `start_thread` | Worker thread exits; all actors on that core stop; internal runtime-error marker set | `Main::hasError()` after the run |
| Exception in `noexcept` context (e.g. `push` OOM, a user handler declared `noexcept`) | `std::terminate` | Process aborts | OS / crash handler |
| `onInit()` returns `false` at runtime (`addRefActor`) | Actor not added | Actor destroyed immediately; never processes events | The code calling `addRefActor` (returns an invalid handle/id) |
| `onInit()` returns `false` at startup (pre-start `addActor`) | Core flagged `BadActorInit` | Core fails to start | `Main::hasError()` after the run; `LOG_CRIT` logs |
| `onInit()` throws at startup | Caught inside `__drive_init__`; converted to an init failure | Core flagged `BadActorInit` (not `ExceptionThrown`); core fails to start | `Main::hasError()` after the run; `LOG_CRIT` logs |
| `push`/`send` to a dead or unknown `ActorId`, or to an actor with no handler for the type | A dead letter on the receiving core | Event dropped and disposed; sender keeps running | The receiving core: `getCoreStats().dead_letters`, a WARN line (the first 16, then one per power of two), its `DeadLetterHandler` — never the sender; design an explicit ack/timeout if the sender must know |
| A watched actor ends, whatever ended it | One `qb::DownEvent{watched, reason}` to each watcher, after its destructor | Nothing else changes; the watcher decides | Each actor that called `watch()` on it — see [Supervision](#supervision) |
| Peer closes, socket error, protocol violation | `on(event::disconnected&&)` | Connection disposed; event delivered to the I/O component | The actor's `disconnected` handler |
| Callback exception (`async::callback`, `scoped_callback`) | Contained and logged on the timer; an inline `callback()` propagates | On the timer: caught by an internal `catch (...)` and logged at WARN with its `what()` (until 3.4: silently). Run inline -- `callback(fn)`, `callback(fn, delay <= 0)` -- `fn` throws into the caller, as a direct call does; `scoped_callback(fn, delay <= 0)` contains and logs it. `async::callback`'s `Timeout` (`src/qb/io/async/io.h:1668`) then deletes itself; `scoped_callback`'s `ScopedTimeout` (`src/qb/io/async/io.h:1886`) does **not** — it is owned by its handle and only marks itself fired | The log only — see [the callback footgun](#the-asynccallback-lifetime-footgun) |

### Dead letters: what reached no actor

An event that reaches no actor is a **dead letter**, and since 3.3 every one of them is accounted for by the core that gave up on it (Huly QB-163). Until then the engine logged one shape — a unicast whose type no actor of the core had registered — and dropped the others in silence, among them the commonest: a unicast to a dead or unknown id whose type *some* actor of the core handles, which is exactly what a stale `ActorId` looks like. The reason travels with the letter, as a `qb::DeadLetterReason` (`src/qb/core/DeadLetter.h:42-63`):

| Reason | What happened |
|---|---|
| `not_found` | No live actor holds the destination id on its core: it never existed, or it was removed — the stale-id and kill/message-race signal. Also a `BroadcastId` of a core the engine does not run (Huly QB-268): every id outside the core set lands on the first core, where such a broadcast reaches no actor |
| `unhandled` | The destination is alive but handles no event of that type: a `registerEvent<E>(*this)` that was never made |
| `stash_overflow` | The destination was in its asynchronous `onInit()` and its stash of early events was full, or refused the memory of one more; the activation fails with it |
| `init_failed` | The event was stashed for an actor whose asynchronous `onInit()` then failed, threw, timed out or was killed: discarded unreplayed |
| `oversize` | Wider than the cross-core mailbox ring (the tail of a `Pipe::allocated_push`): it could never be delivered |
| `peer_stopped` | Queued for a core that has stopped, whose mailbox is full and will not be read again. Reported by the sender's core at the flush that discards it, whether that core goes on or shuts down (until 3.4, only when it shut down: the event stayed queued until then; Huly QB-1370) |

Three things happen to each one, on the core that dropped it: it is counted (`getCoreStats().dead_letters`, and `dead_letters_by_reason` indexed by the reason), it is logged as a WARN — the first 16 of the core one by one, then one line at each power of two with the running count, so a flood of stale ids leaves a bounded trace and no clock is read — and its metadata (type id, source, destination, core, reason; never the event, which is disposed) goes to the core's `qb::DeadLetterHandler`, installed before `start()`:

```cpp
qb::Main engine;
for (qb::CoreId c = 0; c < 2; ++c)
    engine.core(c).setDeadLetterHandler([](qb::DeadLetter const &d) {
        // the core's own thread, mid-pass: short, and synchronised if several cores share it
        qb::io::cout() << "dead letter on core " << d.core << ": " << qb::event_type_name(d.event_id) << " to "
                       << d.destination << " (" << qb::dead_letter_reason_name(d.reason) << ")" << std::endl;
    });
```

An exception that escapes the handler is contained and logged; the core carries on. One window is deliberately left unreported: an event of a type the actor handles, reaching it after it was killed earlier in the SAME pass and before its reap, is skipped by the dispatch without a report — the trampoline every event runs through stays untouched (a call in it cost +4 % on the one-core pass probe), and once the actor is reaped the same id is `not_found`. Two things are deliberately not dead letters: a broadcast that skips a dead actor (it reached the others), and an `EventQOS0` dropped on a full mailbox — that is its contract, counted in `events_dropped`. And one gap is structural: an event in the mailbox of a core that stops, published before or after it did, is disposed when the engine is torn down, after every core is gone, so no core reports it. That mailbox takes what is sent to the stopped core until it is full; only what comes after is reported. The SENDER never learns of a dead letter: when delivery matters to it, an acknowledgement and a timeout are still the design. Every reason is pinned by `qb/tests/core/system/engine/dead-letters.cpp`.

## Actor-level error management

Because an escaping exception stops the whole core, keep failure inside the actor that owns it. Two techniques cover most cases.

### Catch where you can recover

A refused allocation is one more failure you can answer, where you asked (since 3.4, Huly QB-1306): `std::bad_alloc` leaves `registerEvent`, `registerCallback`, `watch`, `build_event`, `spawn` and the start of an `ask`, and each has then done nothing. The `co_await` of an `ask`, of a chunk of `ask_stream` or of a discovery throws when there was no memory to keep the answer. Before the engine runs, `Main()` and `start()` throw and the same engine can be started again, and an `addActor()` answers an invalid id. The one place that does not throw is the send: `push`, `send` and `broadcast` are `noexcept`, and [a pipe that cannot grow ends the program](../4_qb_core/messaging.md).

Wrap any operation that may throw — third-party calls, parsing, allocation you cannot otherwise bound — in a local `try`/`catch`, and turn the failure into a value: log it, reply with a status event, transition to a degraded state, or self-terminate with `kill()`.

```cpp
// src: derived from qb/tests/core/system/init/init-lifecycle.cpp
#include <qb/actor.h>
#include <qb/io.h>
#include <qb/string.h>
#include <stdexcept>
#include <utility>

struct ProcessCommand : qb::Event {
    qb::string<128> command;
    explicit ProcessCommand(qb::string<128> cmd) : command(std::move(cmd)) {}
};
struct CommandStatus : qb::Event {
    bool            success;
    qb::string<256> info;
    CommandStatus(bool ok, qb::string<256> text) : success(ok), info(std::move(text)) {}
};

class CommandHandler : public qb::Actor {
public:
    qb::io::async::task<bool> onInit() override {
        registerEvent<ProcessCommand>(*this);
        co_return true;
    }

    void on(const ProcessCommand &event) {
        try {
            if (event.command.empty())
                throw std::invalid_argument("command cannot be empty");
            // ... perform the work that may throw ...
            push<CommandStatus>(event.getSource(), true, "processed");
        } catch (const std::invalid_argument &ex) {
            push<CommandStatus>(event.getSource(), false, ex.what());
        } catch (const std::exception &ex) {
            // Unexpected: report, then decide whether this actor can continue.
            push<CommandStatus>(event.getSource(), false, "internal error");
            // For an unrecoverable inconsistency, take this actor out of service:
            // kill();
        }
    }
};
```

If you do *not* catch here, the throw stops every actor on the core, not just `CommandHandler`. That is almost never what you want for a recoverable, expected failure.

### Model expected failure as data, not exceptions

When failure is routine — validation rejects input, a resource is momentarily unavailable, a lookup misses — represent the outcome in the reply event rather than throwing. Exceptions are for violated invariants, not control flow.

```cpp
struct ValidateData : qb::Event { int value; };
struct ValidationResult : qb::Event {
    bool is_valid;
    qb::string<128> message;
};
// The responder validates and replies; the caller branches on is_valid.
// No exception is thrown for an invalid-but-expected input.
```

### Self-termination with `kill()`

After an unrecoverable local error, an actor can call `this->kill()` without taking down the core. `kill()` is `noexcept`. The current handler finishes. The core disposes of queued events without calling another handler on that actor and destroys the actor later (`src/qb/core/Actor.h:505-516`). If work must finish, drain it and wait for acknowledgements before calling `kill()`.

`kill()` notifies the actor's watchers — each gets one `qb::DownEvent{…, killed}`, after the destructor ran — and nobody else. To tell a supervisor *why*, `push` it a notification *before* calling `kill()` (see [Supervision](#supervision)).

## The `VirtualCore` fail-stop boundary

When the engine stops, you can ask whether any core failed.

```cpp
// src: derived from qb/tests/core/system/init/init-lifecycle.cpp
#include <qb/main.h>

qb::Main main;
main.addActor<CommandHandler>(/* core */ 0);

main.start(/* async = */ false);   // blocks until all actors on all cores die
if (main.hasError()) {
    // At least one VirtualCore stopped abnormally (bad init or unhandled exception).
    // Inspect logs for the cause; the engine does not expose a per-core reason here.
}
```

`Main::hasError()` is `[[nodiscard]] bool hasError() const noexcept`. It reports `true` while the engine's start-barrier word holds a value at or above the first error sentinel, `VirtualCore::Error::BadInit`. Four flags come from `qb::VirtualCore::Error` (`src/qb/core/VirtualCore.h`); `Main.cpp` adds one internal compound marker for a post-barrier exception:

| Sentinel | Value | Meaning |
|---|---|---|
| `BadInit` | `1u << 9` | The `VirtualCore` itself failed to initialize. |
| `NoActor` | `1u << 10` | The core started with zero actors. |
| `BadActorInit` | `1u << 11` | An actor's `onInit()` failed during startup — either it returned `false`, or it threw (the throw is caught inside `__drive_init__` and converted to this outcome, not `ExceptionThrown`). |
| `ExceptionThrown` | `1u << 12` | An exception escaped during pre-loop startup, such as from an actor constructor. A startup `onInit()` throw is caught in `__drive_init__` and becomes `BadActorInit`. |
| Runtime failure (internal) | `ExceptionThrown \| (1u << 13)` | An exception escaped `__workflow__`. It remains distinguishable from a startup failure so `start()` cannot join a different live core before its caller can stop it. |

`hasError()` collapses all of these to a single boolean; it does not tell you *which* core failed or which sentinel fired. Use it as a post-run health gate (CI, supervised relaunch) and rely on the critical log lines (`LOG_CRIT`) for the specific cause. For finer-grained detection at runtime, build it yourself with the supervision patterns below.

> **Note.** `hasError()` can become true while other cores are still running. A false reading during a run says only that no error has been published *yet*; check it again after `join()` for the final verdict.

## Supervision

qb has no Erlang-style supervision *tree*, but it ships the pieces one is made of: a way to learn that an actor is **gone** (death watch, since 3.3), a way to learn that one is **stuck** (a health check), and a supervisor that restarts children by a strategy, with restart intensity and escalation (`qb::Supervisor`). What a failure means for your application — restart, delegate, degrade, escalate — stays your policy.

### Learning that an actor is gone: death watch

`watch(id)`, from any actor, of an actor on any core, is answered by exactly one `qb::DownEvent{watched, reason}` — after the watched actor's destructor ran, whatever ended it: `killed`, `init_failed`, `init_threw`; at once with `unknown` for an id no actor holds; `core_stopped` when its core had stopped, or ended on an exception (`src/qb/core/DeathWatch.h:41-62`). Register `qb::DownEvent`, or the answer is an `unhandled` dead letter.

```cpp
#include <qb/actor.h>
#include <qb/io.h>
#include <utility>
#include <vector>

class WorkerOwner : public qb::Actor {
    std::vector<qb::ActorId> _workers;

public:
    explicit WorkerOwner(std::vector<qb::ActorId> workers) : _workers(std::move(workers)) {}

    qb::io::async::task<bool> onInit() override {
        registerEvent<qb::DownEvent>(*this);
        for (auto const w : _workers)
            watch(w);                         // any core; nothing to arm, nothing to time out
        co_return true;
    }

    void on(qb::DownEvent const &e) {         // once per worker, after its destructor ran
        qb::io::cout() << "worker " << e.watched << " is gone: " << qb::down_reason_name(e.reason) << "\n";
        // policy: restart it, hand its work to a peer, escalate -- see "Recovery strategies"
    }
};
```

The rest of the contract — `unwatch()` is final even for an answer already on its way, slots are reused but a replacement gets a new generation, so an exact id never answers for its replacement (a logical service address does, and its watch is answered for the instance present when it registered), a watcher that dies first is never told — is in [Writing actors](../4_qb_core/actor.md#death-watch-learning-that-another-actor-is-gone). Before 3.3 the only ways to learn of a death were the dying actor's own report and a health check with a timeout; both remain useful, for what death watch cannot see.

### Learning that an actor is stuck: a health check

Death watch reports death. An actor that is alive but stuck — a handler in an endless loop, a blocking call — answers nothing, and neither does anything else on its core, so no notification can come from there. Ask instead, from another core, with a deadline: `co_await qb::ping(ctx, id, timeout)` answers `false` when no reply came in time (`src/qb/core/patterns/discovery.h:191-192`).

```cpp
struct Unresponsive : qb::Event {
    qb::ActorId worker;
    explicit Unresponsive(qb::ActorId w) : worker(w) {}
};

// in onInit(): every 5 s, ping each worker; one that does not answer within 1 s is reported
spawn([workers = _workers](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
    for (;;) {
        co_await ctx.sleep(std::chrono::seconds(5));
        for (auto const w : workers)
            if (!co_await qb::ping(ctx, w, std::chrono::seconds(1)))
                ctx.push<Unresponsive>(w);    // handled like a DownEvent, by the same policy
    }
});
```

The loop belongs to the actor: killing the actor cancels its sleep and its ping (`cancelled_error`), so nothing of it runs after the destructor — the property a `qb::io::async::callback([this] …)` timer cannot have (see [the callback footgun](#the-asynccallback-lifetime-footgun)).

### Explicit failure reporting by workers

Death watch tells a supervisor *that* a worker is gone; only the worker can say *why*. A worker that detects an unrecoverable internal fault — even one it catches — can `push` its reason to its supervisor before leaving, then `kill()` itself. Its watchers still get their `DownEvent` (`killed`); the report is what turns it into a diagnosis.

```cpp
struct WorkerError : qb::Event {
    qb::string<128> detail;
    explicit WorkerError(qb::string<128> d) : detail(std::move(d)) {}
};

void Worker::on(const DoWork &event) {
    try {
        // ... work that may fail ...
    } catch (const std::exception &ex) {
        push<WorkerError>(_supervisor, ex.what());   // say why
        kill();                                       // then leave: the watchers are told too
    }
}
```

### Recovery strategies

On a detected failure the supervisor picks a policy:

- **Restart.** Create a fresh instance with `addActor` / `addRefActor`. The new actor's `onInit()` is responsible for re-establishing state (reload from a store, query siblings, or start clean). A replacement has a new instance ID even when its slot is reused. Withdraw obsolete watches and update routing tables to that identity; use a logical service address only when following replacements is intended.
- **Delegate.** Reassign the failed worker's pending work to a healthy peer in the pool.
- **Escalate.** If a worker fails repeatedly, or the failure is structural, notify a higher-level manager or alerting actor instead of restarting in a loop.
- **Degrade or stop.** If a critical dependency is gone, stop dependent actors or switch the subsystem into a reduced-capability mode rather than serving incorrect results.

`qb::Supervisor` implements the first and the third for children it spawns: `one_for_one`, `one_for_all` or `rest_for_one`, a restart-intensity cap that calls `on_escalate()`, and — with `qb::supervision::watch` as its last constructor argument — a watch on every child, so a child gone for any reason is restarted, not only one that called `stop()` (`src/qb/core/patterns/supervisor.h:51-60`; [the patterns library](../4_qb_core/patterns_library.md)). The rest — which workers, which timeout, restart versus escalate — is application policy.

## Asynchronous I/O errors

Actors that do network or file I/O through the `qb::io::use<>` helpers receive failures as typed events, not exceptions. The central one is `event::disconnected`.

### `on(event::disconnected&&)`

This is the I/O error notification. It fires for graceful peer shutdown, transport errors (connection reset, host unreachable), protocol violations, DoS-guard trips, and your own explicit `disconnect()` call. The event carries a reason code and optional system error detail:

```cpp
// src: derived from qb/src/qb/io/async/event/disconnected.h
void on(qb::io::async::event::disconnected &&event) {
    if (event.reason == 0 && !event.error_code) {
        // Clean shutdown: the peer's end, or your close_after_deliver() that delivered.
    } else if (event.error_code) {
        // Transport error: event.error_code.message() has the detail. Whoever ended the connection: your own
        // disconnect() or close_after_deliver() whose last write the socket refused reports it too (since 3.4).
    }
    // Clean up per-connection state. Reset protocol parsing state if you keep a protocol:
    //   if (this->protocol()) this->protocol()->reset();
    // For a client, you may schedule a reconnect here (see the callback rules below).
}
```

The `reason` field is an `int`, kept ABI-compatible with raw error codes. The framework-emitted values are defined in `qb::io::async::event::disconnect_reason` (`src/qb/io/async/event/disconnected.h`):

| Reason | `disconnect_reason` | Value | Cause |
|---|---|---|---|
| Peer closed / clean shutdown | `peer_closed` | `0` | Normal shutdown — peer closed, or you closed cleanly. |
| User-initiated | `user_initiated` | `1` | Explicit `disconnect()` from your code (the default `disconnect()` argument), or a handler that closed its object's transport itself (since 3.4, Huly QB-1424). |
| Protocol error | `protocol_error` | `-1` | The protocol marked itself `not_ok()`, in a handler or outside one, or there is none left. A datagram object drops the datagram its protocol refuses and goes on. |
| Message too large | `message_too_large` | `-2` | DoS guard: an incoming message exceeded `max_message_size()`. A datagram object drops that datagram and goes on. |
| Buffer overflow | `buffer_overflow` | `-3` | DoS guard: a read/write buffer exceeded its configured maximum. |
| Handler error | `handler_error` | `-4` | An exception escaped one of the connection's handlers that qb-io dispatched; logged with its `what()`, the connection ended as by a `disconnect()` with this reason (Huly QB-1283). A datagram object is not ended: it drops that datagram. |

Negative values are reserved for the framework. Positive values above `1` are available for application-specific codes (for example, `qbm-http` defines its own positive `DisconnectedReason` set).

### Protocol-level errors

When your `AProtocol` implementation detects malformed input (a bad header, an impossible size field, a framing violation), call `not_ok()` on the protocol. This is a one-way latch — `IProtocol::not_ok()` (`src/qb/io/async/protocol.h`) sets the protocol's status to invalid and it **cannot be cleared**; `reset()` clears parsing buffers but does not restore `ok()`. The I/O component checks `protocol()->ok()` during message processing, and once it reads `false` it disposes the connection and dispatches `on(event::disconnected&&)` with `reason == -1` (`protocol_error`). To use the same io object for another connection you must install a fresh protocol instance via `switch_protocol` — and, on a standalone client, a new transport: `dispose()` has ended the one the connection ended with (Huly QB-1060). A message that is framed and cannot be decoded is refused in `onMessage()` by `refuse_message()`: the same end for a connection, and on a datagram object that datagram alone is dropped (Huly QB-1423).

```cpp
// Inside an AProtocol<MyIO> implementation:
std::size_t getMessageSize() noexcept {
    if (/* header is malformed */) {
        not_ok();        // latch the protocol invalid -> triggers disconnect(reason = -1)
        return 0;
    }
    // ...
}
```

### Low-level socket errors

Errors from the underlying `read`/`write` syscalls are handled inside the transport and `qb::io::async::io` (and `input`/`output`) base classes. They route through the same disposal path and surface as `on(event::disconnected&&)` — you do not catch `errno` yourself; you read `event.error_code` in the handler.

## The `async::callback` lifetime footgun

`qb::io::async::callback` (`src/qb/io/async/io.h`) schedules work on the loop thread. Despite the name it does **not** always defer: `callback(fn)` and `callback(fn, delay <= 0)` run `fn` **inline, right now**; only `callback(fn, delay > 0)` defers, via a heap timer. For "run after the current handler unwinds, on the next loop turn" (no delay), use **`qb::io::async::defer(fn)`** instead (see below). `callback` has two sharp edges that cause use-after-free in practice.

### Exceptions in callbacks are contained, and logged

The timer path wraps the call in `try`, its `catch (...)` logging what it caught at WARN -- with `QB_WITH_LOGGING`, the default (on stdout with `QB_STDOUT_LOGGING` instead; with neither, nothing is written) -- (since 3.4, Huly QB-1283: it was discarded without a word). The inline path of `callback()` wraps nothing -- an exception reaches its caller --, while `scoped_callback()`'s inline path contains and logs it as the timer does:

```cpp
// src: qb/src/qb/io/async/io.h (Timeout::on, abridged)
void on(event::timer const & /*event*/) {
    if (!_delete_only) {
        try { _func(); } catch (...) { /* logged at WARN, with what() */ }   // contained here, never propagated
    }
    delete this;                          // the timer self-deletes regardless
}
```

A throw from inside a callback on its timer does **not** reach the `VirtualCore` fail-stop boundary and does **not** set `hasError()`. It is logged at WARN with its `what()`, and the timer still cleans itself up. Do not rely on a callback throwing to signal anything. If a callback must report failure, have it `push` an event or write a status it owns — and wrap its own risky work in `try`/`catch` if you need to observe the error.

### Fire-and-forget callbacks outlive their captures

`callback()` with a positive timeout allocates a self-deleting `Timeout<F>` on the heap and hands ownership to the event loop. The closure runs at some *later* loop iteration. If that closure captures `this` (an actor) by raw pointer or reference, and the actor is destroyed before the timer fires, the callback dereferences freed memory. ASan does not always catch this — the timing is loop-dependent.

`is_alive()` is **not** a guard for a callback that captures `this`: it reads a member of the actor, so calling it after destruction is already a use-after-free (`qb/src/qb/core/Actor.h:876-879`). Same-core execution does not extend the actor's lifetime. Bind the wait to the actor's cancellation scope with `spawn` and `co_await ctx.sleep(delay)`, then send a self-addressed event through the context; the coroutine must not access actor members after suspension (`qb/src/qb/core/Actor.h:1550-1551`).

Another option is to **own the timer with `scoped_callback`** so it is cancelled deterministically when the actor dies. `scoped_callback` returns `std::unique_ptr<ScopedTimeout<…>>`; store it as an actor member. When the actor is destroyed, the member's destructor stops the watcher and releases its registration, so the callback cannot run after the actor is gone:

```cpp
// src: qb/src/qb/io/async/io.h:1886 (class ScopedTimeout), :1954, :1966-1973 (scoped_callback overloads)
#include <qb/actor.h>
#include <qb/io/async.h>
#include <chrono>
#include <functional>
#include <memory>

class MonitorActor : public qb::Actor {
    // Owned timer: destroyed with the actor, which cancels the pending callback.
    std::unique_ptr<qb::io::async::ScopedTimeout<std::function<void()>>> _timeout;

public:
    qb::io::async::task<bool> onInit() override {
        _timeout = qb::io::async::scoped_callback(
            std::function<void()>{[this]() {
                broadcast<qb::KillEvent>();
                kill();
            }},
            std::chrono::milliseconds(500));
        co_return true;
    }
};
```

This uses the `scoped_callback` helper the framework provides for exactly this case — `ScopedTimeout` owns the timer and cancels it when the actor is destroyed, unlike the self-deleting `Timeout` behind a bare `callback()`. The hazard it removes: *a fire-and-forget callback capturing `this` can outlive the actor and dereference freed memory.* Prefer `scoped_callback` for any timer whose lifetime should be tied to the actor — watchdogs, retry loops, per-connection deadlines. Reserve bare `callback()` for one-shot, self-contained work that captures only owned values.

> **Note.** `callback(func)` with no timeout, and `callback(func, d)` with `d <= 0`, run `func()` *inline, immediately* — not on a later iteration. The lifetime hazard above applies only to the positive-timeout path that defers execution.

### Deferring to the next loop turn: `defer()`

The correct primitive for "continue **after the current event handler returns**, on the next loop turn, with no delay" is `qb::io::async::defer(fn)` — **not** a bare `callback(fn)` (which runs inline) and **not** a `callback(fn, tiny_delay)` timer hack. `defer` posts `fn` to the tail of the current loop turn: it runs once every libev watcher for this turn has unwound, so it never executes re-entrantly from inside a handler.

Use it when a handler must do something that is unsafe inline — above all, destroy or replace the very object it is running on:

```cpp
// src: qb/src/qb/io/async/listener.h:2529 (qb::io::async::defer), :1892 (listener::defer)
// This connection is owned by std::shared_ptr and derives from
// std::enable_shared_from_this<Connection>.
void on(event::disconnected const &) {
    // Reconnect = destroy the current connection and build a new one. Doing it
    // inline here (still inside this handler's dispatch) frees `this` mid-call —
    // a use-after-free. Defer it: it runs after the dispatch has fully unwound.
    auto weak = weak_from_this();
    qb::io::async::defer([weak]() {
        if (auto self = weak.lock()) self->reconnect();
    });
}
```

Captured state is released when the callback fires **or** when the loop is torn down (whichever comes first), so a strong (`shared_ptr`) capture keeps its target alive exactly until then, leak-free. A throwing `fn` is contained and logged at WARN with its `what()`, as a callback on its timer is. Same-thread only. In coroutine code the equivalent cooperative yield is `co_await sleep(std::chrono::milliseconds(0))`.

Decision table:

| You want to… | Use |
|---|---|
| Continue after this handler unwinds (next turn, no delay) | `defer(fn)` |
| Run after a real timed delay (timeout / deadline) | `callback(fn, delay)` with `delay > 0` (or `scoped_callback` for actor-owned timers) |
| Run inline, right now | just call `fn()` (or `callback(fn)`) |

## Pitfalls

- **Letting an exception escape a handler.** It stops every actor on the core, not just the one that threw. Catch recoverable failures locally; reserve uncaught throws for genuinely unrecoverable invariant violations where stopping the core is acceptable.
- **Throwing across a `noexcept` boundary.** A throw from `push`'s OOM path or a user handler declared `noexcept` calls `std::terminate` and bypasses even `start_thread`'s catch. Keep `noexcept` code non-throwing.
- **Throwing a non-`std::exception` type.** It is caught — the worker boundary has a `catch (...)` beside the `catch (const std::exception &)` and both publish a phase-appropriate error — but only the typed arm can log *what* was thrown, so the crash report names nothing. Throw standard exception types.
- **Treating `push` failure as catchable.** Sending is `noexcept` and never reports a bad destination to the SENDER. A message to a dead or unknown `ActorId` is dropped — and since 3.3 reported as a dead letter by the core that received it — but nothing comes back. If delivery matters, design an explicit acknowledgement plus a timeout.
- **Relying on a callback exception to signal anything.** `async::callback` contains an exception on its timer -- logged, never propagated -- and its timer self-deletes anyway (`scoped_callback`'s does not, but it contains them just the same). Report via an event or owned state instead.
- **Fire-and-forget callbacks that capture `this`.** A deferred `callback()` can run after the actor is destroyed; even calling `is_alive()` through that pointer is a use-after-free. Use an actor-scoped `spawn` with `ctx.sleep()` and a context event, or own the timer with `scoped_callback`.
- **Reusing a `not_ok()` protocol.** `not_ok()` is irreversible and `reset()` does not clear it. To continue on the same transport, install a new protocol with `switch_protocol`.
- **Reading `hasError()` mid-run.** It reflects the start barrier and is only meaningful after the engine has stopped. For live health, `watch()` the actors you depend on (one `DownEvent` when one is gone) and `co_await qb::ping` the ones that might be stuck — see [Supervision](#supervision).
- **Reusing a logical service watch while its predecessor's answer is on its way.** Instance generations distinguish replacements. A logical service watch, however, retains its requested address and captured incarnation until answered; watching that same address again is a no-op while pending. `unwatch()` the address before starting a new watch of it.

## See also

- [Core invariants](../7_reference/core_invariants.md) — the scheduling and lifecycle guarantees this page builds on.
- [I/O invariants](../7_reference/io_invariants.md) — the asynchronous-runtime guarantees behind `disconnected` and the callback rules.
- [The async system](../3_qb_io/async_system.md) — `callback`, `scoped_callback`, timeouts, and the event loop in depth.
- [Resource management](./resource_management.md) — RAII, actor lifecycle hooks, and deterministic cleanup.
- [Patterns cookbook](./patterns_cookbook.md) — request/response, ack/timeout, and worker-pool recipes used by the supervision examples.
