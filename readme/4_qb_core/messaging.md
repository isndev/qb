# Inter-actor messaging: the address is the route

> **Audience:** Adopter · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported) — d519f005

An `ActorId` is a 64-bit generation/core/slot value. Its encoded core selects the transport; the receiving core compares the complete instance identity before dispatch. Logical service addresses are resolved to an instance before activation or routing. Buffer ownership then determines ordering, relocation and payload lifetime.

**Prerequisites:** [Writing actors](./actor.md) · [The event system](../2_core_concepts/event_system.md) — **See also:** [The pipe: qb's one buffer](../0_foundations/buffers.md) · [The engine](./engine.md) · [Core invariants](../7_reference/core_invariants.md) · [Concurrency primitives](../0_foundations/concurrency_primitives.md)

## The address is the route

`ActorId` stores `[generation:32 | core:8 | slot:24]` in one `uint64_t`. `index()` names the encoded core (0..255), while the public `CoreId` remains `uint16_t`. `slot()` / `sid()` return the 24-bit slot as `ActorSlotId` (`uint32_t`). Ordinary instance slots are `1..0xFEFFFF`: 16,711,679 arithmetic positions per core before reservations, retired slots and resource limits.

Tags `1..65534` retain `ServiceId:uint16_t` and encode into `0xFF0000 | tag`. Generation zero identifies a logical service address; a nonzero generation identifies one service instance. Slot zero and the service zero-tag slot are invalid. Slot `0xFFFFFF` with generation zero is broadcast. Every actual ordinary/service actor has nonzero generation; release advances it and exhaustion retires the slot. Exact identity comparison includes all 64 bits.

Use the checked numeric `ActorId::from_raw` / `raw64()` codec. The previous 32-bit constructor/conversion is removed: this changes source compatibility and ABI, requiring consistent consumer/module/plugin rebuilds. IDs are scoped to an engine run and contain no engine/node epoch for durable or process-wide identity. Source: `src/qb/core/ActorId.h` (`ActorId`, `BroadcastId`), `src/qb/core/VirtualCore.cpp` (`ActorIdPool::release`).

```mermaid
flowchart LR
    A["push&lt;E&gt;(dest, …)"] --> B["dest.index()"]
    B --> C["__getPipe__(core)<br/>one VirtualPipe per destination core"]
    C --> D{"same core?"}
    D -->|yes| E["stays in the pipe<br/>drained by this core's __receive__"]
    D -->|no| F["flush to the peer's Mailbox<br/>MPSC ring enqueue"]
    F --> G["peer receives complete buckets"]
    E --> H["logical service destination?<br/>capture current instance once"]
    G --> H
    H --> I["activation gate, then exact-instance routing"]
```
Source: `src/qb/core/VirtualCore.h` (`push`, `__getPipe__`), `src/qb/core/VirtualCore.cpp` (`__receive_events__`, `__resolve_destination__`), `src/qb/core/Main.cpp` (`SharedCoreCommunication::send`).

A logical `getServiceId<Tag>(core)` destination selects the service current when its core receives the message; `getDestination()` in the handler then reports the captured instance ID. Stashed activation traffic stays bound to that instance. An old instance-addressed event cannot reach a replacement, and a handle never follows a reused slot within the run. A logical message still queued before receipt may intentionally reach the replacement. Source: `src/qb/core/VirtualCore.cpp` (`__receive_events__`, `__stash_event__`), `src/qb/core/VirtualCore.h` (`__actor_slot__`, `ActorHandle::get`).

Nothing in that path looks an actor up by identity across a thread boundary. The sender resolves a **core**, appends bytes to a buffer it owns exclusively, and the destination core turns those bytes back into an event on its own thread. The one cross-thread structure is the mailbox ring: the flush writes it, and so do `send`, `reply` and `forward`, which try it at once.

Both buffers store the same unit. A `qb::VirtualPipe` is `qb::allocator::segmented_pipe<EventBucket>` (`src/qb/core/Event.h:1025`) — a FIFO of 256 KB segments drawn from the core's `segment_pool` (`src/qb/core/VirtualCore.h:388`; the pool carves them eight to a 2 MB slab from the process-wide `slab_cache`, [Buffers](../0_foundations/buffers.md#events)), which grows by linking a segment and never moves an event once queued — and an `EventBucket` is one cache line wide — `QB_LOCKFREE_EVENT_BUCKET_BYTES`, which is `QB_LOCKFREE_CACHELINE_BYTES`, 64 bytes on common targets (`src/qb/utility/prefix.h:66-68`, `:138-140`). An event occupies a whole number of contiguous buckets and records that count in its own 16-bit header. The destination side is a `SharedCoreCommunication::Mailbox`, one per core, reached through `getMailBox(CoreId)`; it derives from `qb::lockfree::mpsc::block_ringbuffer<EventBucket, MaxRingEvents>` — many producers, one consumer, no lock (`src/qb/core/Main.h:513`, `:725-726`, `:861`). Its idle-wait policy is a `qb::duration` set per core; [the engine page](./engine.md#latency-what-a-core-does-when-it-has-nothing-to-do) owns that.

That is also why the send API needs no handle to the runtime. `VirtualCore::_handler` is a `thread_local` pointer to "the core running on this thread" (`src/qb/core/VirtualCore.h:89`), and because actors are thread-affine it is always the right core — so `Actor::push` is one forward through it:

```cpp
template <typename _Event, typename... _Args>
_Event &
Actor::push(ActorId const &dest, _Args &&...args) const noexcept {
    return VirtualCore::_handler->template push<_Event>(dest, id(), std::forward<_Args>(args)...);
}
```
<!-- src: qb/src/qb/core/VirtualCore.h:1553-1557 -->

`Actor::send` is the same one-line shape (`src/qb/core/VirtualCore.h:1559-1563`), and so is `Actor::broadcast` (`src/qb/core/VirtualCore.h:1586-1590`). So are the non-template members: `getPipe` (`src/qb/core/Actor.h:1393-1400`, reading the thread's table of outbound pipes, `src/qb/core/Pipe.h:106`, bound with the core by `__bind_thread__`, `src/qb/core/VirtualCore.h:93-101`), `reply` and `forward` (`src/qb/core/Actor.cpp:860-877`), `time` (`src/qb/core/Actor.cpp:741-744`). No lock, no atomic, no fence appears anywhere on that path.

### A `Pipe` is per destination **core**, not per destination actor

`getPipe(dest)` returns a `qb::Pipe`, which is a `VirtualPipe *` plus the two endpoint ids (`src/qb/core/Pipe.h:95-98`), and the `VirtualPipe` it points at is selected by `dest.index()` alone:

```cpp
inline Pipe
VirtualCore::getProxyPipe(ActorId const dest, ActorId const source) noexcept {
    return {__getPipe__(dest.index()), dest, source};
}
```
<!-- src: qb/src/qb/core/VirtualCore.h:1437-1440 -->

Two actors on the same core therefore share one outbound buffer. The core prepares `_pipe_of_core` from `CoreSet::resolve` at construction (`src/qb/core/VirtualCore.cpp:56-59`); the selector then reads the cached pipe pointer (`src/qb/core/VirtualCore.h:1428-1433`). `Actor::getPipe` and `Actor::to` construct their wrappers inline in `Actor.h`, with a private buffer-selection call. Retaining a `Pipe` or builder avoids repeating that selection, but the cost depends on the caller and compiler; `to(dest)` also provides a readable chain.

## One event, core A to core B

The journey of a single `push` across a core boundary, in the order it happens.

**On the sending core, inside the handler.**

1. `Actor::push<E>(dest, args...)` forwards to `VirtualCore::push<E>(dest, id(), args...)`.
2. `router::ensure_disposer<Event, E>()` registers a type-erased destructor for `E` if it is not trivially destructible. This runs at the *enqueue* funnel because that is the one place which statically knows the type; without it every drop path later would free bytes without running `~E()` (`src/qb/core/VirtualCore.h:1396`; `src/qb/system/event/router.h:1764-1783`).
3. `__getPipe__(dest.index())` selects the outbound buffer for the destination core.
4. `pipe.allocate_back(BUCKET_SIZE)` reserves `ceil(sizeof(E) / sizeof(EventBucket))` buckets at the tail. `BUCKET_SIZE` is `allocator::getItemSize<E, EventBucket>()` (`src/qb/system/allocator/pipe.h:45-47`).
5. `detail::prepare_event_storage` zeroes that whole bucket range **in debug builds only** — the relocation guard in step 9 scans the bytes after the routing header, and an event's range is never fully written by its payload (`src/qb/core/Event.h:306-311`).
6. The event is placement-newed into the reservation, then `fill_event` stamps `id`, `dest`, `source` and `bucket_size` into the header (`src/qb/core/VirtualCore.h:1402-1408`, `:1328-1346`).
7. `push` returns a reference into the pipe. It stays valid until the handler that obtained it returns — see [below](#the-reference-push-returns-lives-until-your-handler-returns).

**At the next flush, in `__flush_all__`.** For a push from a handler in the drain or from a tick, the first attempt comes on the next pass. An I/O callback or coroutine that runs before the flush can send in this pass. A full ring can delay delivery.

8. The flush walks each non-empty outbound pipe one segment at a time — `front()` is the head segment's live range, and no event straddles two — stepping over whole events by their `bucket_size` (`src/qb/core/VirtualCore.cpp:609-635`).
9. The flush groups whole events and calls `SharedCoreCommunication::send_run` with the producer core's resolved index. It takes as many whole events as fit. In debug builds the guard scans each payload after the three routing words. It ignores the source and destination IDs and rejects a word that points into the payload (`src/qb/core/VirtualCore.cpp:627-641`, `src/qb/core/Main.cpp:259-274`, `:424-452`).
10. The producer copies those buckets into its ring in the destination mailbox and calls `notify()` (`src/qb/core/Main.cpp:467-469`). The engine constructs the rings at startup. On Windows it commits the headers first and the slot pages as needed. A forwarded event keeps its original source ID, but the forwarding core writes its own ring.
11. The pipe cursor advances by the number of buckets sent. The receiver owns the events and runs their destructors. If the first event does not fit, the core checks its size and QoS before it retries or drops it.

**On the destination core, on its next pass.**

12. `__receive__` calls `_mail_box.consume_all(fn, _event_buffer->data(), MaxRingEvents)`, which copies a contiguous batch out of *each* producer ring into the core's own `EventBuffer` — the third argument bounds one producer's batch, not the total, so every peer core is read on every pass (`src/qb/core/VirtualCore.cpp:491-500`).
13. `__receive_events__` walks that batch bucket-by-bucket, `reinterpret_cast`ing each offset to an `Event *` and trusting `bucket_size` to find the next one (`src/qb/core/VirtualCore.cpp:372-384`). The core's own pipe is walked by the same function; there an event may be [wider than `bucket_size` can say](#wider-than-the-header-can-say).
14. A logical service destination is resolved to the current instance before activation/stashing; ordinary instance destinations are already complete. `_router.route(*event, onError)` then performs exact-instance dispatch. It does not reset event liveness: the transport copy already has `alive == 0`. Source: `src/qb/core/VirtualCore.cpp` (`__receive_events__`).
15. The router resolves `event.getID()` to the per-type resolver. Actor destinations probe the ordinary bank first; a miss classifies service/broadcast destinations for the secondary path. Bounds, occupancy and the complete 64-bit key are checked before `dispatch_trampoline` recasts the stored pointer and calls `handler.on(event)` (`src/qb/system/event/router.h:854-957`).
16. After the handler returns, or while its exception unwinds if it throws, the same call disposes the event -- a guard's destructor, not a catch block, which would stop MSVC from inlining `route()`: `~E()` runs exactly once, on the receiving core, at an address the event was never constructed at (`src/qb/system/event/router.h:882-892`).

Two things in that sequence are worth pinning down, because they are where the surprises live: step 11 (nobody destroys the source copy) and step 16 (somebody destroys the *relocated* copy).

### `is_alive()` is checked at dispatch, not at enqueue

Nothing filters an event addressed to a dead actor on the way in. The actor stays in the router's handler map until `VirtualCore::removeActor` has destroyed it and reaches `unregisterEvents(id)`, at the end of the pass (`src/qb/core/VirtualCore.cpp:1502-1504`), so between `kill()` and the reap it is still a routing target. What stops it receiving is the trampoline:

```cpp
auto &handler = *static_cast<_Handler *>(opaque_handler);
if constexpr (qb::has_is_alive<_RawEvent>) {
    if (handler.is_alive())
        handler.on(event);
}
```
<!-- src: qb/src/qb/system/event/router.h:852-861 -->

While a killed actor is still registered before its reap, dispatch checks `is_alive()` on the destination core: the event is copied, flushed, routed and disposed, but its handler is skipped. After reap removes its subscription, the missing-handler or missing-type path above handles the unicast as a dead letter and still disposes it.

### An event nobody subscribed to

If no resolver for the event type was ever installed on the destination core, `memh::route` takes its `onError` branch. `VirtualCore` hands a unicast to `__dead_letter__` with reason `unhandled` when an actor lives under the destination id, or `not_found` when none does; it stays silent for a broadcast (`src/qb/core/VirtualCore.cpp:432-441`) -- unless the broadcast names a core the engine does not run, which `Event::__broadcast_here__` refuses -- one inline compare of the broadcast's core with the thread's (`Event::__core_scope__`, bound with `VirtualCore::_handler` by `VirtualCore::__bind_thread__`) -- and its cold half `Event::__broadcast_elsewhere__` reports as `not_found`: the question the router's broadcast branch and the default events' resolver ask before they fan one out (Huly QB-268): every id outside the core set lands on the first core, and such a broadcast is owed to none of its actors. The router disposes the event through the registry populated at enqueue (`src/qb/system/event/router.h:1578-1620`). A resolver persists after its last subscription is removed: in that case its per-handler lookup reports a missing destination through `Event::__undelivered__`, then disposes the event (`src/qb/system/event/router.h:938-958`, `:882-892`; `src/qb/core/VirtualCore.cpp:1899-1908`). Both paths are why `ensure_disposer` belongs at enqueue rather than `subscribe`: a type pushed but never subscribed still needs its payload destroyed.

## The primitives at a glance

Every one of these is a member of `qb::Actor`, `const` and `noexcept`, and callable from any handler, from `onInit()`, and from an `on(qb::LoopEvent const&)` tick. Each sets this actor as the event's source.

| Primitive | Ordering | Event object | Trivially destructible? | Handler takes | Destination |
|---|---|---|---|---|---|
| `push<E>(dest, …)` | FIFO per source → dest | new, at the pipe **tail** | no — the receiver runs `~E()` | — | one `ActorId`, or `BroadcastId(core)` |
| `to(dest).push<E>(…)` | same as `push` | same | no | — | one `ActorId` |
| `getPipe(dest).allocated_push<E>(n, …)` | same as `push` | same, plus an `n`-byte tail | no | — | one `ActorId` |
| `send<E>(dest, …)` | **none** | new, at the pipe tail like `push`, handed to the peer's ring at once and retracted from the pipe when that succeeds (`src/qb/core/VirtualCore.h:1350-1377`) | **enforced for `EventQOS0`** — those may be dropped without disposal | — | one `ActorId` |
| `broadcast<E>(…)` | **none** (one `send` per core) | one per core | same as `send`, on every remote core | — | every actor on every core |
| `reply(event)` | none (goes through `send`) | **reuses** the received event | n/a | `on(E&)` non-const | back to `event.source` |
| `forward(dest, event)` | none (goes through `send`) | **reuses** the received event | n/a | `on(E&)` non-const | new `ActorId`, `source` preserved |
| `push_reply(event)` | FIFO with this actor's pushes to the source (goes through `push`) | **reuses** the received event | n/a | `on(E&)` non-const | back to `event.source` |
| `push_forward(dest, event)` | FIFO with this actor's pushes to `dest` (goes through `push`) | **reuses** the received event | n/a | `on(E&)` non-const | new `ActorId`, `source` preserved |

**When `send` wins over `push`, measured.** `send` hands the event to the peer's ring at once instead
of leaving it in the outbound pipe for the pass's flush. That is a win for ONE event with nothing
behind it to batch — a request whose reply the sender then idles for — and a loss on sustained
traffic: on the all-to-all `big` shape (120 actors, one request in flight per actor) `send<>` measured
26.1 ns per round trip against `push<>`'s 24.9 on g++-14, because the flush of the (core, core) pipe
still carries a batch and `send<>` gives that up, along with ordering (measured in the qb-vs-others benchmark,
TUNING guide §9.6, Huly QB-48). `push` is the default for a reason; `send` is not its faster spelling.

When in doubt the answer is `push`.

### `to(dest)` — chaining over one pipe

`to(dest)` returns an `Actor::EventBuilder`, which holds a `qb::Pipe` and whose `push` forwards to `Pipe::push` and returns the builder for chaining (`src/qb/core/Actor.h:713-752`; `src/qb/core/VirtualCore.h:1609-1614`):

```cpp
// src: derived from qb/tests/core/system/messaging/messaging-api.cpp (EventBuilderPushActor)
to(stats_id)
    .push<CounterIncrement>("login_attempts")
    .push<TimerStart>("session");
```

`EventBuilder::push` discards the event reference rather than returning it, which is what a chain of calls needs: to fill an event after its construction, use `push` and its reference.

## `push` and `send` are the same allocation, from two ends

The two primitives make the same tail reservation; they differ in what happens next. Everything else in their contract follows from that. (Until 3.1 `send` carved from the *front* of a doubling `allocator::pipe`; the segmented pipe has no front end, and the retraction below is what replaced it.)

```cpp
// push
auto *const raw = pipe.allocate_back(BUCKET_SIZE);
```
<!-- src: qb/src/qb/core/VirtualCore.h:1402 -->

```cpp
// send
auto *const raw = pipe.allocate_back(BUCKET_SIZE);
…
if (dest.index() != _index) {
    if (try_send(data)) {
        pipe.free_back(BUCKET_SIZE);
        // … and count it as sent: no flush will ever see it
    } else [[unlikely]] {
        __send_blocked__(); // a full mailbox: one blocked attempt, out of line; the flush delivers it (QB-356)
    }
}
```
<!-- src: qb/src/qb/core/VirtualCore.h:1350-1377 -->

`allocate_back` reserves at the tail of the head-most segment with room, or of a fresh one from the core's pool: the event joins the FIFO stream and is delivered by the next flush, in order with everything already queued to that core ([what the segmented pipe does on each push](../0_foundations/buffers.md#events)).

Then `send` does the thing `push` cannot: it attempts an immediate cross-core delivery and, on success, **retracts the allocation**. `free_back` moves the segment's end cursor back by exactly the reservation — exact because nothing was queued in between, so the reservation is still the tail. The event never enters the outbound stream, so it can arrive *before* events queued earlier by `push`. That is the unordered contract, stated as a mechanism rather than as a rule.

Three consequences fall out of the retraction, and only the third is a compile error:

- **If the immediate attempt fails, or the destination is this same core, the retraction does not happen** and the event stays in the pipe to be flushed normally. `send` is not "no buffering"; it is "buffering it can undo".
- **The retraction is a cursor move, not a destructor call.** Nothing runs `~E()` on that storage.
- Hence the `static_assert`, and hence its exact scope:

```cpp
if constexpr (event_qos0_type<T>) {
    static_assert(std::is_trivially_destructible_v<T>, "EventQOS < 2 require to be trivially destructible");
}
```
<!-- src: qb/src/qb/core/VirtualCore.h:1336-1338 -->

It fires only for types deriving from `qb::EventQOS0`. A plain `qb::Event` subclass holding a `std::vector` compiles through `send` — and, on every path where it is actually *delivered*, is destroyed exactly once by the receiver, which `SendNonTrivialPayload.{SameCore,CrossCore}DestroysEveryPayloadExactlyOnce` pins to a zero live-object balance (`qb/tests/core/system/messaging/send-nontrivial-payload.cpp`). What the requirement protects is the **drop** path, and only `EventQOS0` events have one: a best-effort event that fails its single `try_send` during the flush is skipped without being disposed, on the strength of one `qos` test (`src/qb/core/VirtualCore.cpp:2292-2299`). Derive fire-and-forget events from `qb::EventQOS0` so the compiler holds you to it.

That assertion is quoted above from `VirtualCore::fill_event`, which is where it lived alone until 3.0 — and `fill_event` is reached by `push` and `send` but **not** by `Pipe::push` / `Pipe::allocated_push`, which duplicate it. So `to(dest).push<E>()` and `getPipe(dest).allocated_push<E>()` accepted a QoS-0 event owning heap and leaked it on every backpressure drop: measured at 18977 live payloads out of 20000 enqueued, against a core too busy to drain. The same rule now also sits in `qb::detail::routing_safe_type_id<T>` (`src/qb/core/Event.h`), the one function all four spellings call — the same place, and for the same reason, as the routing-field shadow guard.

> **QoS is a binary backpressure policy, not a priority order.** `qb::EventQOS2` and `qb::EventQOS1` are both `using … = Event` (`src/qb/core/Event.h:600`, `:610`); the base `Event` header encodes `qos = 2` and `EventQOS0`'s constructor sets it to `0` (`src/qb/core/Event.h:443`, `:617-621`). The only read of that field is the flush's `if (!event.state.bits.qos)` gate (`src/qb/core/VirtualCore.cpp:2292`). Events drain in FIFO order whatever their QoS.

**Prefer `push`.** `send` buys the possibility of skipping one flush cycle on a cross-core hop and costs the ordering guarantee outright. Reach for it when ordering is genuinely irrelevant *and* you have measured that it matters.

## The reference `push` returns lives until your handler returns

`push<E>(dest, …)` returns `E&` so you can finish populating the event after construction:

```cpp
// src: derived from qb/tests/core/system/messaging/messaging-api.cpp:145-147
auto &e          = getPipe(_to).allocated_push<TestEvent>(32);
e.has_extra_data = true;
copyAllocatedPayload(e);
```

That reference **stays valid until the handler or callback that obtained it returns** — whatever else is pushed in between — and not one instruction longer. The header says so itself:

> The returned reference lives until the handler or callback that obtained it returns — not merely until the next event is queued, and not one instruction longer.
> — the `@attention` on `Actor::push` (`src/qb/core/Actor.h:1121-1133`)

The pipe is segmented (`qb::allocator::segmented_pipe`, `src/qb/system/allocator/segmented_pipe.h:379-380`). `allocate_back` has two branches, and neither moves anything already queued:

- **Fast path** — the reservation fits in the tail segment: a compare and a cursor add (`src/qb/system/allocator/segmented_pipe.h:536-543`). Nothing moves.
- **Growth** — the tail cannot hold the reservation, so a segment is taken from the core's pool (or carved from a slab, the first time) and linked behind it (`src/qb/system/allocator/segmented_pipe.h:479`). What the earlier segments hold is untouched; there is no reallocation and no compaction, so no earlier reference moves.

What ends the reference is the engine **consuming** the event, and it only does that between handlers: the next receive pass for a same-core destination (`src/qb/core/VirtualCore.cpp:483-490`), the next flush for a remote one (`src/qb/core/VirtualCore.cpp:702`). So the reference is good for the rest of the handler that obtained it:

```cpp
auto &evt = push<UpdateValue>(target_id, /*key=*/7, /*value=*/0.0);
push<Other>(target_id);        // links a segment if it must; `evt` does not move
evt.value = 42.5;              // OK — still the handler that pushed it
```

Two limits remain. A **coroutine** handler must finish with the reference **before its first `co_await`** — the suspension returns to the engine, which consumes the pipe. And the reference must never be kept in a member or otherwise outlive the handler. Until 3.2 the rule was far sharper (the contiguous pipe reallocated or compacted at the next push, and compaction left a stale reference silently aliasing a different event); code written to that rule is still correct, only stricter than it needs to be. Pinned by `SegmentedPipeContract.*` in `qb/tests/io/unit/core/segmented-pipe.cpp` and, end to end through the engine, by `PushReferenceStability.*` in `qb/tests/core/system/messaging/push-reference-stability.cpp`.

## Payloads must be trivially **relocatable**, not merely copyable

An event is moved by raw `memcpy`: the bytes are copied to a new address and the source is abandoned **without running a destructor there**. A member holding a pointer into its own storage therefore keeps addressing the old bytes after the move.

C++20 has no `is_trivially_relocatable` trait, clang's builtin rejects `std::vector` (which is safe here), and without reflection a `static_assert` cannot inspect an event's members. So there is no compile-time check, and there cannot be one. `qb::string<N>`, plain data, `std::unique_ptr`, `std::shared_ptr` and `std::vector` are all fine. A **by-value `std::string` is not**: on libstdc++ a short string's `_M_p` addresses its own inline `_M_local_buf`, so the receiver reads reused memory and `~basic_string()` calls `operator delete` on a pointer that never came from the heap. libc++ recomputes `data()` from `this`, so the defect is structurally invisible on macOS and corrupts only on Linux.

The other standard containers are tied to their address in one library or another, `std::forward_list` apart. Hold them behind a smart pointer:

| Held by value | libstdc++ (Linux) | libc++ (macOS) | Microsoft's library (`cl`, `clang-cl`) |
|---|---|---|---|
| `std::vector`, `std::forward_list` | fine | fine | fine, see below for Debug |
| `std::string`, `std::filesystem::path` | not when short or empty | fine | fine |
| `std::deque`, and `std::queue` or `std::stack` over it | fine | fine | not in any build: its iterators read the old address |
| `std::list`, `std::map`, `std::set`, the unordered containers | not: the object is part of the chain of its nodes | not, for the same reason; an empty `std::map` answers wrong without a crash | fine |
| `std::function` | fine | not when it stores a small callable in place | not when it stores a small callable in place |

**Debug builds of Microsoft's library.** By default they give every container a link back to its own address, to check iterators with (`_ITERATOR_DEBUG_LEVEL` 2). The byte copy leaves that link on the old place, and a handler that iterates a `std::vector` member stops on an assertion such as `can't dereference out of range vector iterator`, or not, depending on what the old place holds by then. qb therefore compiles itself, and through CMake every target that links it, with `_ITERATOR_DEBUG_LEVEL=0`: a container is laid out as in Release. A Debug build keeps the checks that need no such link, an index out of range among them, with the library of Visual Studio 2022 17.14 or newer (`_MSVC_STL_HARDENING=1`). [Building](../7_reference/building.md#microsofts-iterator-checks) says what that asks of the other libraries of the program, and how to keep the checks.

**The rule is not scoped to cross-core delivery.** An event is relocated at two independent points, and only the second crosses a core:

| Where | What moves it | Applies to a same-core `push`? |
|---|---|---|
| `reply` / `forward` | same-core paths compose a copy in the stable self pipe; remote replies fill their producer ring before publication, with a full-ring fallback into the outbound pipe (`src/qb/core/VirtualCore.cpp:1608-1741`; `src/qb/core/Main.cpp:345-421`) | **yes** |
| The cross-core hop | sender pipe → mailbox ring → receive buffer: two more `memcpy`s | no |

For a destination on the current logical core, raw `send` reserves directly in that core's stable `_self_pipe`, avoiding a second destination lookup before updating the write cursor. It still copies and clears the transported `alive` flag; cross-core routing, fallback buffering and metrics retain their existing paths (`src/qb/core/VirtualCore.cpp:1583-1598`, `:2491-2496`).

Pipe growth used to be a third: until 3.2 the contiguous pipe `memcpy`d everything it held when it grew and `memmove`d it when it compacted. The segmented pipe does neither — but the two relocations above are enough to keep the rule, so nothing about what a payload may contain has changed.

### What the debug guard does, and the two things it cannot see

A debug build skips the three routing words. It scans the remaining buckets, including padding, for a pointer-sized word that addresses this payload. It ignores words equal to the source or destination ID. A match triggers an assertion.

```cpp
for (std::size_t off = routing_header_bytes; off + sizeof(std::uintptr_t) <= bytes; off += alignof(std::uintptr_t)) {
    std::uintptr_t word = 0;
    std::memcpy(&word, base + off, sizeof(word));
    if (word >= payload && word < hi && word != dest && word != source)
        return true;
}
```
<!-- src: qb/src/qb/core/Main.cpp:268-274 -->

It is `#ifndef NDEBUG`, so release pays nothing (`src/qb/core/Main.cpp:315`). Two gaps follow from where it sits:

- **It never runs for same-core delivery**, which does not go through the mailbox layer at all — the exact path the table above says is *not* exempt.
- **It looks for a word addressing the event's current bytes.** A self-pointer that an earlier `reply` or `forward` already left dangling points at the old bytes, outside the scanned range, and passes.

It is also only sound because every construction site zeroes the bucket range first. An event's range is not fully written by its payload — dead bytes inside `sizeof(E)`, tail padding, an `allocated_push` tail — and those bytes come out of a recycled buffer, so a stale value that happens to address the range makes the guard fire on a perfectly relocatable payload. That was measured at 2 runs in 30 on `qb-core-test-system-shutdown-saturation` before `prepare_event_storage` was introduced, with the offending words at offsets 40 and 56 of a 64-byte event whose live members end at 52 (`src/qb/core/Main.cpp:231-241`). Treat a clean debug run as evidence, not proof. Pinned by `RelocatablePayload.*` / `RelocatablePayloadDeathTest.*` in `qb/tests/core/system/messaging/relocatable-payload.cpp`.

## `reply` and `forward` reuse the event in place

`reply` exchanges the complete destination and source identities. Same-core delivery reserves stable
self-pipe storage; a reply larger than one allocator bucket copies its whole bucket range first, then writes the
swapped IDs and a cleared ownership bit into the copy. The original is marked consumed after its
payload has been copied (`src/qb/core/VirtualCore.cpp:1608-1687`).

A remote reply reserves all required ring slots before copying. Its synchronous fill callback handles
both contiguous runs at wrap, rewrites the original header, then publishes once with a release store.
The receiving core may consume and destroy the payload immediately after publication. A full ring
runs no fill callback and leaves the original unchanged until the normal buffered fallback takes it
(`src/qb/core/Main.cpp:345-421`; `src/qb/system/lockfree/spsc.h:415-440`;
`src/qb/core/VirtualCore.cpp:1690-1701`).

`forward` changes the destination while **preserving the original source**, so a downstream reply
returns to the original client. It has separate local-copy and remote-publication paths
(`src/qb/core/VirtualCore.cpp:1704-1741`). Both operations preserve payload bytes and ownership rules.

`detail::event_wire` rewrites complete 64-bit IDs, including their generations. Its occupied header is 24 bytes; the `header_bytes` constant is a 16-byte copy chunk, not the occupied header length. The copy includes the second chunk containing the source identity and preserves the payload in whole allocator buckets. Layout assertions pin destination at byte 8 and source at byte 16. This code does not promise the former single-vector header store or a performance gain. Source: `src/qb/core/Event.h` (`detail::event_wire::swap_dest_source`, `set_dest`, `copy`).

### `alive` is an ownership bit, and it is settled at the copy

`Event::is_alive()` answers one question for the dispatcher: *did this event's bytes move on?* After the handler returns, the router runs `~E()` only if the bit is clear (`src/qb/system/event/router.h:618-619`). The contract since 3.2 is that **every delivered copy carries `alive == 0`** — `swap_dest_source` and `set_dest` clear the bit when rewriting the complete IDs, and `event_wire::copy` clears it in the copy — while `reply()`/`forward()` raise the ORIGINAL's flag only after the copy has been taken. Three consequences follow:

- **Receipt does not rewrite liveness.** A relocated event already has `alive == 0`. Logical service receipt may rewrite the destination once to capture its instance before activation/routing.
- **A reply or forward consumes the event.** Do not reply and then forward the same object: both operations relocate its bytes without invoking a payload copy constructor, so repeating one can duplicate ownership held by a `unique_ptr` or fail to increment shared ownership. Construct distinct typed output events before the first transfer when one input must fan out.
- **`send(Event const&)` refuses to relocate a raised flag.** Its cross-core fast path is the raw mailbox copy of the original bytes, which would carry the bit; an already-replied event handed back to it (`Actor::send(Event const&)` is module API) goes through the local pipe instead, whose copy clears it (`src/qb/core/VirtualCore.cpp:1583-1598`, `:2491-2496`). Before 3.2 the receive-side store masked exactly this case, and the shape it hid — forward cross-core after a reply — delivered an event the receiver never destroyed.

Three consequences:

- **The handler must take the event by non-const reference.** Both mutate it in place; `void on(E const&)` will not compile against `reply(event)`.
- **Both retain the eager, unordered `send` contract,** so a replied or forwarded event carries no ordering guarantee relative to your pushes to the same destination.
- **Both copy the received event's bytes** into a pipe or the peer's mailbox, so the relocation rule applies to them unconditionally, same core or not.

A broadcast event can be neither replied to nor forwarded: `Actor::reply` and `Actor::forward` test `event.dest.is_broadcast()`, log a warning and return without sending (`src/qb/core/Actor.cpp:860-866`, `:869-877`). After either call the event is consumed — do not read or modify it.

The heterogeneous router stores the full key, handler pointer and typed dispatch pointer in each dense
slot. This private entry type uses `dispatch != nullptr` for occupancy: subscription always installs
a non-null trampoline, and erase resets the entry. The table of the event types does the same with the resolver it
owns for each. Every other key table keeps a separate occupancy bit, so a zero value or null pointer can still be present. The ordinary and service banks retain full-ID
comparison; neither lookup nor erase allocates. Broadcast snapshots copy handler/dispatch pairs and
restore their own range on nested dispatch (`src/qb/system/event/router.h:167-212`, `:820-845`,
`:975-1004`). On the measured x64 builds the heterogeneous slot is 24 bytes instead of 32; allocator
rounding and cached-region adoption mean this is a slot-size reduction, not a promise about RSS.

## `broadcast`, and the two ways to fan out

```cpp
for (const auto it : _engine._core_set.raw())
    send<T>(BroadcastId(it), source, init...);
```
<!-- src: qb/src/qb/core/VirtualCore.h:1387-1388 -->

One `send` per registered core, addressed to `BroadcastId(core)`. Note `init...` rather than `std::forward<_Init>(init)...`: forwarding an rvalue would move it into the first core's event and leave every later core constructing from moved-from arguments — an empty string on every core but one (`src/qb/core/VirtualCore.h:1382-1386`).

On the receiving side, a broadcast destination makes the router snapshot every subscribed handler for that type into a `thread_local` buffer and then dispatch from the snapshot, because a handler may subscribe or unsubscribe during the walk — a handler can register another actor for that event type, growing its dense bank (or rehashing the generic sparse table) under a live iterator (`src/qb/system/event/router.h:975-1004`).

To reach every actor on **one** core, push to a `qb::BroadcastId` instead. That keeps `push`'s ordering, because it goes through the ordinary tail allocation:

```cpp
broadcast<SystemNotice>("shutting down");          // every actor, every core — via send
push<CacheFlush>(qb::BroadcastId(1), "users");     // every actor on core 1 — via push, ordered
```

`broadcast` uses `send` for each core. Only a `qb::EventQOS0` event can be dropped on a full ring at flush time. Such events must be trivially destructible. To share bulk data, use an ordinary event with a `std::shared_ptr`.

## The size ceiling, and what happens past it

An event's in-pipe footprint must fit the destination mailbox ring. The two constants are close together and easy to conflate:

| Constant | Value at a 64-byte bucket | What it sizes |
|---|---|---|
| `SharedCoreCommunication::MaxRingEvents` | `65535 / 64` = **1023** buckets (≈ 64 KiB) | each per-producer SPSC ring inside a mailbox (`src/qb/core/Main.h:447`) |
| `VirtualCore::MaxRingEvents` | `65536 / 64` = **1024** buckets | the per-core `EventBuffer` the receive path copies into (`src/qb/core/VirtualCore.h:176`) |
| `VirtualCore::kMaxDeliverableBuckets` | = the first of the two, **1023** | the widest event `__flush_all__` will even attempt (`src/qb/core/VirtualCore.h:178`) |

The ring enqueue is all-or-nothing, so an event wider than 1023 buckets is not *backpressured* — it is permanently undeliverable, however much the consumer drains. Retrying it would hold the whole FIFO pipe to that core hostage behind it, and `Main::join()` would never return. The flush therefore separates the two cases before it retries anything:

```cpp
if (unlikely(event.bucket_size == 0 || event.bucket_size > kMaxDeliverableBuckets)) { // 0: wider than it can say
    cur += __drop_oversize__(event);
```
<!-- src: qb/src/qb/core/VirtualCore.cpp:674-676 -->

`__drop_oversize__` disposes the event (its destructor *does* run), the pipe advances past it, and the next pass goes on with the rest of the pipe (until 3.4 the same pass did, Huly QB-1375). **The message is lost and nothing at the call site says so** — the traces are a `LOG_CRIT` naming source, destination and bucket count, and an `oversize` dead letter on the sending core (counted in `CoreStats`, handed to its `DeadLetterHandler`). Pinned by `OversizeEvent.OversizedEventDoesNotWedgeTheEngine` in `qb/tests/core/system/messaging/oversize-event-probe.cpp`.

The ceiling is the mailbox's, so it holds between two cores only. On its own core an event is delivered whatever its width, and so are its `reply` and its `forward` there.

### Wider than the header can say

`bucket_size` is 16 bits: 65 535 buckets, 4 MiB less one bucket with the default size. Above it, which only `allocated_push` can ask for, the field is 0 (`qb::detail::event_wire::width_field`), never a part of the width. An event so wide is wider than a pipe's 256 KB segment, so it has a segment to itself and nothing is ever placed behind it: the core reads the width from that segment's header (`qb::detail::event_wire::buckets`). To another core that runs it is an oversize event as any other: an `oversize` dead letter, and what is queued behind it arrives. What is still queued for a core that has stopped is discarded, wide or not, as `peer_stopped` dead letters. On its own core it is delivered, answered, forwarded and destroyed as any other. One thing differs for your code: `getSize()` returns 0 for it, so let such an event carry the length of its payload in a member.

Until 3.4 the field held the low 16 bits of the width (Huly QB-1387). 65 536 buckets read 0: the event was never delivered nor destroyed, and the flush to another core discarded all that was queued behind it, without a dead letter. A wider one read as a small one, and its payload was taken for the events behind it. Pinned by `WideEvent.*` in `qb/tests/core/system/messaging/wide-event.cpp`.

### `allocated_push` sizes the **tail**, not the event

```cpp
size += sizeof(T);
size = size / sizeof(EventBucket) + static_cast<bool>(size % sizeof(EventBucket));
```
<!-- src: qb/src/qb/core/Pipe.h:337-340 -->

The `size` argument is the **extra bytes after the event object**; `sizeof(_Event)` is added internally and the sum is rounded up to whole buckets. So `allocated_push<E>(0)` reserves exactly one event's worth — the event is never under-allocated — and a non-zero `size` is correct only when you intend to write raw bytes into the region immediately following the event, the way `AllocatedPipePushActor` does with `allocated_push<TestEvent>(32)` plus a 32-byte tail (`qb/tests/core/system/messaging/messaging-api.cpp:145-148`).

Passing `sizeof(E) + n` counts the event twice. Keep the total within the destination ring. On the same core there is no such limit, but [`getSize()` is 0 above 65 535 buckets](#wider-than-the-header-can-say). For heap data, pass zero as shown below.

```cpp
auto blob = std::make_shared<std::vector<char>>(256 * 1024);
qb::Pipe pipe = getPipe(processor_id);
// 0, not blob->size(): the blob lives on the heap, so the event's in-pipe
// footprint is just the event. blob->size() would reserve 256 KiB and put the
// event 4x past the 1023-bucket cross-core ceiling — dropped, with a LOG_CRIT.
pipe.allocated_push<BlobEvent>(0, blob);
```

**Size the event small, not the payload.** `allocated_push` reserves the bytes that follow the event; the ceiling that matters is the destination ring, and no hint moves it.

### Alignment: one bucket, never more

Every queue an event crosses holds `EventBucket`s and advances in whole buckets, so an event starts on a bucket boundary and on nothing stronger: a pipe segment's first event already sits one bucket past the segment's header, and two events aligned to two buckets, one bucket apart, cannot both be. `qb::Event` is aligned to exactly one bucket (the cache line, 64 bytes by default) and every event inherits that. An event that asks for more -- `struct alignas(128) E : qb::Event`, or a member held by value with that alignment -- is refused at compile time since 3.3, by a `static_assert` on `qb::detail::event_fits_bucket_alignment<T>` in `qb::detail::routing_safe_type_id<T>`, the funnel every sink reaches (Huly QB-269). Until then it compiled at every sink and was constructed misaligned, which UBSan reports as a store to a misaligned address. Keep over-aligned data behind a pointer member.

## Ordering, stated exactly

The runtime makes one ordering promise:

> Events delivered with `push` (or `Pipe::push`, or `to(dest).push`) from a **single source actor** to a **single destination actor** are processed by the destination in the exact order they were pushed.

It holds because `push` appends to the tail of one buffer and the destination drains that buffer front to back, and because a `VirtualCore` is single-threaded and an actor never migrates, so no handler ever runs concurrently with another handler of the same actor.

What it does **not** cover:

- **No cross-source ordering.** If A and B both push to C, each source's own subsequence is preserved; the merge is unspecified.
- **No cross-destination ordering.** Two pushes from A to different actors have no relationship — even when both destinations are on the same core, because the flush and the drain interleave with the peers' own work.
- **`send` is unordered, period** — see the retraction above.
- **Ordering.** Across cores, `reply` and `forward` try the ring immediately. They can overtake earlier pushes. If the ring is full, the answer joins the pipe. Use `push_reply(event)` or `push_forward(dest, event)` to keep FIFO order with earlier pushes to that destination. For a cross-core answer queued during the drain, the first flush attempt comes on the next pass. See `ReplyIsImmediate.*` and `PushReply.*` in `qb/tests/core/system/messaging/messaging-reply-forward.cpp`.
- **`broadcast` fans out as independent sends.** Per-recipient there is no ordering at all; across recipients there is no global order.

## The event header

`qb::Event` is cache-line aligned with a 24-byte occupied header: state, bucket count, type, then two complete 64-bit ActorIds. Its aligned base size alone does not determine a derived event's bucket count. On the observed arm64 layout with 64-byte buckets, a plain byte-array payload of 40 bytes occupies one bucket, while 41 occupies two. Other member alignment and ServiceEvent/CorrelatedEvent fields can change this boundary; check the actual event type. Source: `src/qb/core/Event.h` (`Event`, `detail::event_wire`), `tests/core/unit/core/event-header.cpp` (payload-boundary assertions).

```cpp
    union Header {
        struct {
            uint32_t : 16, : 8, alive : 1, qos : 2, factor : 5;
        } bits;
        uint8_t prot[4] = {'q', 'b', '\0', 4 | ((QB_LOCKFREE_EVENT_BUCKET_BYTES / 16) << 3)};
    } state;
    uint16_t bucket_size;
    id_type  id;
    // for users
    id_handler_type dest;
    id_handler_type source;
```
<!-- src: qb/src/qb/core/Event.h:424-449 -->

Three details are load-bearing:

- **The bit-fields live in a named struct, never as bare union members.** In a union every member sits at offset 0 and each bit-field declarator is its own member, so `alive`, `qos` and `factor` would all alias one another *and* `prot[0]`: writing `alive` would rewrite `qos`, and `reply()` would mutate the `'q'` of the magic on every call. Inside a struct the `: 16, : 8` padding declarators do their job and place `alive` at bit 24 — `prot[3]`, the one byte the default initialiser encodes.
- **`id_type` is `EventId` (a `uint16_t`) in every build mode.** It used to be `const char *` under `!NDEBUG`, which moved `dest` from offset 8 to offset 16. Cross-core events are memcpy-relocated and `libqb-core` is installable, so a consumer built with the other `NDEBUG` read `dest` at the wrong offset and routed to a garbage `ActorId`, silently. The human-readable name moved to a side registry — `qb::event_type_name(id)`, diagnostics only (`src/qb/core/Event.h:377-390`, `:587-590`).
- **`bucket_size` is 16 bits**, which is what keeps the whole header inside one cache line, and it is 0 for an event [wider than that](#wider-than-the-header-can-say). `getSize()` multiplies it back out by the bucket size (`src/qb/core/Event.h:506-509`).

Type ids are dense and assigned once per type on first use, cached in a per-type block-scope static (a relaxed atomic read on every enqueue, no guard), and recorded in a process-wide registry keyed by `typeid(T).name()` so that a second image whose own static failed to coalesce recovers the id `T` already has instead of minting a colliding one (`src/qb/core/Event.h:251-268`). A `type_id<T>()` value is stable for the life of the process and **not** stable across runs; do not persist it.

## `noexcept` on the message path

`push`, `send`, `broadcast`, `reply`, `forward`, `Pipe::push` and `Pipe::allocated_push` are all `noexcept`, yet they grow a pipe buffer — which can throw `std::bad_alloc` — and run your event's constructor in place, which can throw anything. A throw cannot cross a `noexcept` boundary, so **any such failure calls `std::terminate()` and aborts the process** (`src/qb/core/Actor.h:1134-1138`; `src/qb/core/Pipe.h:148-160`).

This is a design position, not an oversight: events are expected to be small, allocation-light messages on an adequately provisioned system, and an allocation failure in the messaging hot path is treated as fatal. Keep event constructors cheap, and move heap data in through an already-allocated `std::shared_ptr` rather than allocating inside the constructor.

## Pitfalls

- **Holding a `push` reference past the handler.** It lives until the handler returns, across further pushes, but not across a `co_await` and never in a member: the event is delivered and destroyed meanwhile.
- **A by-value `std::string` in an event.** Not valid on any path, not just cross-core. Use `qb::string<N>` for inline text, or box it behind a `std::shared_ptr`. The debug guard catches the common case on the cross-core hop only.
- **Using `send` because it "looks faster".** It costs the ordering guarantee outright and only sometimes skips a flush cycle. The default answer is `push`.
- **A non-trivially-destructible `send` payload.** Delivery is safe — the receiver destroys it exactly once. The drop path is not, and only `EventQOS0` events have one, which is exactly where the `static_assert` fires. Derive fire-and-forget events from `qb::EventQOS0`.
- **Sizing `allocated_push` to the payload.** The argument is the trailing bytes after the event; `sizeof(E)` is added for you. An oversized event is dropped cross-core with a `LOG_CRIT` and nothing at the call site fails.
- **Replying to or forwarding a broadcast.** Logged and dropped. Build a fresh unicast event instead.
- **Taking the event by `const&` and then calling `reply`/`forward`.** Both mutate in place; declare `void on(E &event)`.
- **Assuming `reply` keeps its place in the `push` order.** It goes through `send`. If a response must follow earlier pushes in order, `push_reply` it (or `push_forward`): the same reuse of the event, through `push`.
- **Allocating inside an event constructor under memory pressure.** The `noexcept` path terminates the process.

## See also

- [The pipe: qb's one buffer](../0_foundations/buffers.md) — the cursor model, the three branches of `allocate_back`, and why memory only grows. This page is that mechanism applied to events.
- [Writing actors](./actor.md) — the send API in the context of an actor's life, and what happens to a coroutine when the actor dies.
- [The engine](./engine.md) — the loop pass that runs the flush and the receive, and the backpressure policy behind a failed `try_send`.
- [The event system](../2_core_concepts/event_system.md) — defining event types, `qb::string<N>` versus `std::string`, and handler registration.
- [Concurrency primitives](../0_foundations/concurrency_primitives.md) — the MPSC ring the flush enqueues into.
- [Core invariants](../7_reference/core_invariants.md) — the same guarantees in reference form.
