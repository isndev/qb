# qb-core features and capabilities

> **Audience:** Adopter · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported)

This page catalogs the capabilities of `qb-core` — the actor runtime built on `qb-io` — and links each one to the page that documents it in depth.

**Prerequisites:** [Core concepts: the actor model](../2_core_concepts/actor_model.md), [qb-io module overview](../3_qb_io/README.md) — **See also:** [qb-core overview](./README.md)

---

## Summary

`qb-core` provides the actor model on top of the `qb-io` asynchronous event loop: a base [`qb::Actor`](./actor.md) class, a typed event system, a multi-threaded engine ([`qb::Main`](./engine.md) plus one [`qb::VirtualCore`](./engine.md) worker thread per core), lock-free inter-core messaging, and C++20 coroutine integration. Each capability below is a one-line entry pointing at its owning page; the owning page holds the authoritative signatures and contracts.

The public surface is reachable through four umbrella headers: `<qb/actor.h>` (actor and pipe), `<qb/main.h>` (engine), `<qb/event.h>` (event base and system events), and **`<qb/patterns.h>`** — the entire patterns library (`qb::ask`, `answer`, `ask_all`, `PubSub`, `Supervisor`, `run_saga`, …) lives under `qb/core/patterns/` and is reachable only through it. `qb-core` also ships `<qb/actorid.h>`, `<qb/coreset.h>`, `<qb/icallback.h>` and `<qb/string.h>` for the individual vocabulary types.

---

## Actor lifecycle and management

Owned by [Mastering `qb::Actor`](./actor.md).

| Capability | API | One-line summary |
|---|---|---|
| Actor base class | `qb::Actor` | Base class for every user actor; encapsulates state behind sequential, single-threaded event handling. |
| System-unique identity | `qb::ActorId` | `id()` identifies one actor incarnation in 64 bits. It packs a 32-bit generation, an 8-bit core and a 24-bit slot. |
| Initialization checkpoint | `virtual qb::io::async::task<bool> onInit()` | Async init **coroutine** run after construction and ID assignment; register events / acquire resources, and optionally `co_await` (sleep, `qb::ask` a peer, run a pattern). `co_return true` activates; `co_return false` or an uncaught exception aborts and destroys the actor. While suspended the actor is *Activating* (inbound unicast stashed + replayed FIFO once active, bounded by an activation deadline). |
| Graceful termination | `kill()` | Marks the actor for removal; the owning `VirtualCore` finishes the in-flight handler before destruction. |
| Liveness query | `is_alive()` / `is_active()` | `is_alive()` is `true` until `kill()` takes effect; `is_active()` also requires a completed `onInit()` (false during the Activating window). |
| RAII destruction | `virtual ~Actor()` | Runs only after the actor is fully removed from its core; member RAII cleanup is safe here. |
| Opting out of the default handlers | `qb::no_default_events` | Constructor tag that skips the five default system-event handlers (`KillEvent`, `SignalEvent`, `PingEvent`, `UnregisterCallbackEvent`, `RequireEvent`). Since 3.2 a semantic choice, not a saving: a default event dispatches through the actor registry, not a per-type table, so there is no subscription to skip. |
| Identity and timing accessors | `id()`, `getIndex()`, `getName()`, `getCoreSet()`, `time()`, `now()` | Read-only accessors; `time()` returns a `uint64_t` nanosecond count cached once per loop iteration, and `now()` returns the same instant as a `qb::wall_time` — prefer `now()` with the `std::chrono` time vocabulary. |
| Core counters | `getCoreStats()` → `qb::CoreStats` | A copy of the hosting core's cumulative counters: passes, events received, events published into other cores' mailboxes, publishes that met a full mailbox, `EventQOS0` drops, io callbacks. The caller's core only; a view across cores is gathered with `qb::ask_all` ([the engine](./engine.md#counting-what-a-core-has-done)). |

Actor creation entry points:

| API | Where it lives | Summary |
|---|---|---|
| `qb::Main::addActor<A>(core_id, args...)` | [Engine](./engine.md) | Add one actor to a specific core before `start()`; returns its `qb::ActorId`. |
| `main.core(id).builder().addActor<A>(args...)` | [Engine](./engine.md) | Fluent `ActorBuilder` for adding several actors to one core and collecting their IDs. |
| `Actor::addRefActor<A>(args...)` | [Actor](./actor.md) | Create a child actor on the **same core**; returns a phase-aware `qb::ActorHandle<A>` (empty handle if creation failed). |
| `Actor::addRefHandle<A>(args...)` | [Actor](./actor.md) | `addRefActor` marked `[[nodiscard]]` — same call, both return `qb::ActorHandle<A>` (`RefActorHandle<A>` is an alias of `ActorHandle<A>`). |

---

## Event system and asynchronous messaging

Owned by [Event messaging between actors](./messaging.md).

| Capability | API | One-line summary |
|---|---|---|
| Event base class | `qb::Event` | Cache-line-aligned base for every inter-actor message; carries header state, a type id, and dest/source IDs. |
| Per-type identifiers | `qb::type_id<T>()` | Assigns a dense, collision-free `TypeId` from a monotonic atomic counter the first time it is queried for a type. |
| Event subscription | `registerEvent<E>(*this)` / `unregisterEvent<E>(*this)` | Subscribe (typically in `onInit()`) or unsubscribe an actor from an event type at runtime. |
| Type-safe dispatch | `void on(E&)` / `void on(E const&)` | The handler invoked for each registered event type; a non-const reference is required to use `reply()` or `forward()`. |

Quality-of-service levels. QoS is a **binary backpressure policy**, not a priority ordering — there is no High/Medium/Low dispatch. Events drain in FIFO order regardless of QoS; the only place `state.qos` is read is the cross-core flush, where it is a binary gate:

| Type | `state.qos` | Behavior on cross-core backpressure |
|---|---|---|
| `qb::Event` (aliases `qb::EventQOS2`, `qb::EventQOS1`) | `2` (default) | Guaranteed delivery: bounded spin-then-yield retry until the slot drains. Both `EventQOS2` and `EventQOS1` are `using ... = Event` aliases with no behavioral difference — the base `Event` encodes `qos == 2`, and the flush gate only tests `qos != 0`, so the two names are documentation, not dispatch. The one core it is not retried for is a core that has stopped: the event is then a `peer_stopped` dead letter. |
| `qb::EventQOS0` | `0` | Best-effort: dropped after a single failed `try_send`, never retried. Distinct subclass that sets `state.qos = 0`. |

Sending methods:

| Method | Ordering | Constraint | Use case |
|---|---|---|---|
| `push<E>(dest, args...)` | Ordered per source/dest pair | None; supports non-trivially-destructible events | Default, recommended. |
| `send<E>(dest, args...)` | Unordered | Event type should be trivially destructible; a `qb::EventQOS0`-derived one **must** be | Low-latency fire-and-forget. |
| `broadcast<E>(args...)` | N/A | Event **should be trivially destructible** for cross-core delivery (fans out via `send`) | Deliver to every actor on every core. |
| `push<E>(qb::BroadcastId(core), args...)` | Ordered | None | Deliver to every actor on one core. |
| `reply(event)` | N/A | Non-const `Event&` | Return a received event to its source by swapping dest/source. |
| `forward(dest, event)` | N/A | Non-const `Event&` | Re-route a received event to a new destination, preserving its source. |

Lower-level and batched sending:

| API | Summary |
|---|---|
| `to(dest)` returns `qb::Actor::EventBuilder` | Fluent helper that chains ordered `push<E>()` calls over one destination pipe, avoiding repeated pipe lookups. |
| `getPipe(dest)` returns `qb::Pipe` | Direct access to the typed channel to a destination for performance-critical paths. |
| `pipe.allocated_push<E>(tail_bytes, args...)` | Reserve `tail_bytes` raw bytes right after the event, in the same contiguous range. |

---

## Concurrency, parallelism, and scheduling

Owned by [Engine — `qb::Main` and `VirtualCore`](./engine.md). See also [Core concepts: the threading model](../2_core_concepts/threading_model.md).

| Capability | API | One-line summary |
|---|---|---|
| Engine controller | `qb::Main` (alias `qb::engine`) | Owns the `CoreInitializer`s, spawns one worker thread per `VirtualCore`, and drives start/stop/join and signal handling. |
| Worker thread | `qb::VirtualCore` | Per-thread worker that owns its actors and runs an independent event loop backed by a `qb::io::async::listener`. |
| Static actor affinity | actor placement at `addActor` time | Actors are assigned to a core at creation and never migrate between cores. |
| Lock-free inter-core messaging | `qb::lockfree::mpsc::block_ringbuffer` mailboxes | Cross-core events travel through MPSC ring buffers with no mutex on the hot path. |
| Idle latency policy | `CoreInitializer::setLatency(qb::duration)` / `Main::setLatency(qb::duration)` | `qb::duration::zero()` (the default) busy-spins for lowest latency; a positive value sleeps when idle to trade latency for CPU. |
| CPU affinity | `CoreInitializer::setAffinity(qb::CoreIdSet)` | Pin a worker thread to specific physical CPUs; `qb::NoAffinity` lets the OS scheduler choose. |
| Lifecycle control | `Main::start(bool async = true)`, `Main::stop()`, `Main::join()`, `Main::hasError()` | Start the engine (optionally blocking), request a clean stop, wait for workers, and check for startup/runtime errors. |
| Stop-token cancellation | `std::stop_source` / `std::stop_token` | The engine uses C++20 stop tokens for signal-free shutdown across all platforms. |
| Signal handling | `Main::registerSignal`, `Main::unregisterSignal`, `Main::ignoreSignal` | Route OS signals into engine shutdown. |

---

## C++20 coroutine integration

The lifetime story — what a `kill()` does to a coroutine that is already parked — is owned by [Writing actors](./actor.md#killed-while-parked); the awaitables and which of them are cancellation-aware, by [qb-io: C++20 coroutines](../3_qb_io/coroutines.md); the shapes they compose into, by [Actor patterns](./patterns.md#coroutines-for-async-io).

| Capability | API | One-line summary |
|---|---|---|
| Launch a coroutine from a handler (recommended) | `Actor::spawn(func)` | Starts a *scoped* `qb::io::async::task<void>` that runs concurrently with the actor and is cancelled when the actor is killed; the actor keeps handling events while the coroutine is suspended at a `co_await`. |
| Launch a detached coroutine | `Actor::spawn_detached(func)` | Not cancelled when its actor dies; can finish afterwards only while another actor keeps the same VirtualCore running. |
| Lifetime-safe context | `qb::CoroContext` / `qb::ScopedCoroContext` | Captures the actor's `ActorId` by value at spawn time; its `push<E>(...)` and `push_to<E>(dest, ...)` remain valid even if the parent actor is destroyed during a `co_await`. The scoped variant adds cancellation-aware ops, and is what the free function `qb::ask(ctx, ...)` takes. |
| Cancellation-aware context outside `spawn` | `Actor::context()` | Returns the same `ScopedCoroContext` a `spawn()` body receives, available wherever you hold the actor — most notably **inside `onInit()`**, which is what makes a `co_await` during init cancellable when the actor is killed (`src/qb/core/Actor.h:1583`). |
| Resolve a pending `qb::ask` | `Actor::resolve_ask(e)` | Consumes an own correlated response: delivers if live, discards if obsolete (`src/qb/core/Actor.h:1626`). |
| Coroutine introspection | `has_active_coroutines()`, `active_coroutine_count()` | Inspect pending asynchronous work before destroying an actor. |

The safety contract — never touch actor members after a `co_await`, copy all needed state by value before the first suspension, and use only `CoroContext` afterward — is detailed and illustrated under [qb-io: safe integration with `qb::Actor`](../3_qb_io/coroutines.md#safe-integration-with-qbactor).

---

## Actor patterns and utilities

Owned by [Common actor patterns and utilities](./patterns.md).

| Capability | API | One-line summary |
|---|---|---|
| Periodic callbacks | `qb::ICallback` + `registerCallback(*this)` | The core calls `on(qb::LoopEvent const&)` after dispatch. It skips ticks if any actor awaits removal. Keep the body short and non-blocking. |
| Service actors | `qb::ServiceActor<Tag>` | One instance per `VirtualCore`, identified by a unique `Tag`; reached on the same core via `getService<MyService>()`. |
| Dependency discovery | `require<TargetActor>()` | Broadcasts a `PingEvent`; live actors of the target type reply with `qb::RequireEvent`, handled with `is<TargetActor>(event)`. |
| Safe child references | `qb::ActorHandle<T>` (alias `RefActorHandle<T>`) | The return type of `addRefActor<T>()`. Phase-aware: `get()` resolves the live actor on demand and yields `nullptr` while it is Activating, after a failed init, or once it died. `operator->` requires `ready()` and asserts in debug when unavailable (`Actor.h:2660-2665`). `id()` is usable immediately; `ready()` / `co_await ready_async(ctx)` wait for an async-init child. |

---

## Pitfalls

- **`send()` is conventionally reserved for trivially destructible events.** Prefer `push()` for events holding `std::vector`, a smart pointer, or any other type with a non-trivial destructor. The rule is a usage contract on `send()`, not a hard requirement; the compiler enforces it only for `qb::EventQOS0`-derived events, which are the ones the engine may drop on backpressure without disposing them — a delivered event is destroyed exactly once by the receiver whichever primitive queued it. QoS is a binary cross-core backpressure policy (guaranteed vs best-effort), not a priority ordering; events drain in FIFO order regardless of QoS.
- **A by-value `std::string` is not valid in an event on *any* path.** The runtime memcpy-relocates events — `reply`/`forward` byte-recycle the event, on the same core too, and a cross-core hop copies it twice — and a short `std::string` points into its own storage on libstdc++. Use `qb::string<N>` or box it (see [Event messaging](./messaging.md)).
- **`onInit()` is the normal place to call `registerEvent<E>()`, not the only legal one.** The header says "typically called within the actor's `onInit()`"; constructor-body registration also works, because the actor's id is assigned in the initializer list before the body runs, and `registerEvent` may also be called at runtime from any handler. What `onInit()` uniquely gives you is the failure path: returning `false` aborts startup and destroys the actor before it processes any message. (`src/qb/core/Actor.h:1011`)
- **`no_default_events` actors do not respond to signals** unless they subscribe to `qb::SignalEvent` explicitly in `onInit()` — that is the one `Main::stop()` and SIGINT/SIGTERM travel on. `qb::KillEvent` covers only a peer pushing one at you; it plays no part in engine shutdown.
- **`reply()` and `forward()` consume the event.** After either call the received event object must not be used again in the handler; both require a non-const `on(E&)` handler.
- **`on(qb::LoopEvent const&)` and every handler run on the `VirtualCore` thread.** Blocking or long-running work stalls every actor on that core. A coroutine started with `spawn` runs on that same thread. In the coroutine, use `co_await ctx.offload(fn, copied_values...)` to run blocking work on the pool. You can also give the work to an actor on a dedicated core.

---

## See also

- [Mastering `qb::Actor`](./actor.md) — defining, initializing, and managing actors.
- [Event messaging between actors](./messaging.md) — events, QoS, and every sending method in depth.
- [Engine — `qb::Main` and `VirtualCore`](./engine.md) — startup, shutdown, affinity, and inter-core communication.
- [Common actor patterns and utilities](./patterns.md) — service actors, periodic callbacks, discovery, and referenced actors.
- [Core concepts: the threading model](../2_core_concepts/threading_model.md) — how cores, threads, and actor affinity fit together.
