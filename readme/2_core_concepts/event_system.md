# The event system

> **Audience:** Adopter · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported)

Events are the only channel through which actors communicate; this page covers how to define them, how the five delivery primitives differ, and what ordering and lifetime guarantees the runtime makes.

**Prerequisites:** [The actor model](./actor_model.md) — **See also:** [Concurrency model](./concurrency.md), [Asynchronous I/O model](./async_io.md), [qb-core: event messaging](../4_qb_core/messaging.md), [qb-core: the actor](../4_qb_core/actor.md)

## Summary

In qb, actors never share memory and never call each other's methods across the actor boundary. They exchange typed messages called *events*. An event is a small C++ object that derives from `qb::Event`; the runtime carries it from a source actor to a destination actor and invokes the destination's handler for that exact type. Because each actor processes its events one at a time on a single `VirtualCore` worker thread, an event handler never races against the actor's other handlers, and the actor's state stays free of locks.

This page is grounded in two headers: `qb/core/Event.h` (the event base class and its variants) and `qb/core/Actor.h` (the send and receive API). The lower-level pipe mechanics referenced here live in `qb/core/Pipe.h`.

## Concepts

### `qb::Event`: the message base class

Every message exchanged between actors derives publicly from `qb::Event`, defined in `qb/core/Event.h`. The base class is cache-line aligned (`QB_LOCKFREE_CACHELINE_ALIGNMENT`) and carries the metadata the runtime needs to route and recycle the message. Those fields are private; you read them through accessors and never set them yourself.

| Accessor | Returns | Meaning |
| --- | --- | --- |
| `getID()` | `Event::id_type` | The event's type identifier, used to dispatch to the matching `on()` handler. |
| `getSource()` | `qb::ActorId` | The `ActorId` of the actor that sent the event. |
| `getDestination()` | `qb::ActorId` | The `ActorId` the event was routed to. |
| `getQOS()` | `uint8_t` | Quality-of-service level: `2` on the base `Event` (the default), `0` on `EventQOS0`. Read only by the cross-core flush, as a binary `!= 0` gate. |
| `is_alive()` | `bool` | Framework liveness bit used during event reuse by `reply()`/`forward()`. |
| `getSize()` | `std::size_t` | Total bytes the event occupies in the pipe (its bucket count times the bucket size). |

The type identifier is assigned by `qb::type_id<T>()`, a dense, collision-free 16-bit counter incremented once per distinct type on its first use and cached in a per-type block-scope static (`qb::detail::type_id_for`: a constant-initialised slot and a relaxed atomic, no guard on the hot path). It is stable for the lifetime of the process and safe across concurrent first use; you do not assign or compare it manually.

Treat events as plain data carriers. The receiving actor reads the data and decides what to do; keep behavior in the actor, not in the event.

### Defining your own events

Derive a `struct` (or `class`) from `qb::Event` and add data members. The framework constructs your event in place inside the destination pipe, forwarding the constructor arguments you pass to the send call.

```cpp
// src: qb/src/qb/core/Event.h; examples/01-actors/02-messaging.cpp (derived from)
#include <qb/core/Event.h> // qb::Event
#include <qb/string.h>     // qb::string<N>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// 1. A pure signal: a type with no payload.
struct StartProcessing : qb::Event {};

// 2. Plain data members.
struct UpdateValue : qb::Event {
    int    key;
    double value;
    UpdateValue(int k, double v) : key(k), value(v) {}
};

// 3. A fixed-capacity string member: no heap allocation, trivially destructible.
struct LogLine : qb::Event {
    qb::string<128> text; // up to 128 chars
    explicit LogLine(const char *msg) : text(msg) {}
};

// 4. Heap-owned text. NOTE: a by-value std::string is NOT safe in an event -- a short one
//    points into its own inline buffer on libstdc++, and the runtime memcpy-relocates events
//    (pipe growth, reply/forward, every cross-core hop -- same core is no exception).
//    Box it (or use qb::string<N> above) so only a heap pointer travels.
struct UserCommand : qb::Event {
    std::shared_ptr<std::string> input;
    explicit UserCommand(std::string in)
        : input(std::make_shared<std::string>(std::move(in))) {}
};

// 5. Large payload shared by pointer, so only the pointer is copied across cores.
struct ProcessBuffer : qb::Event {
    std::shared_ptr<std::vector<std::uint8_t>> buffer;
    explicit ProcessBuffer(std::shared_ptr<std::vector<std::uint8_t>> b)
        : buffer(std::move(b)) {}
};
```

Guidance for payload data:

- **Small POD-like data:** direct members are the right choice.
- **`qb::string<N>`:** use when a string has a known, modest maximum length. It avoids heap allocation and stays trivially destructible, so it is usable with `send()` as well as `push()`.
- **`std::vector` and smart pointers:** valid with `push()`. The framework calls the event's destructor after delivery, so these members are cleaned up correctly. They are **not** permitted with `send()`.
- **Any other standard container, and `std::function`:** hold it through a `std::shared_ptr` or a `std::unique_ptr`. Each of them is tied to its own address in one standard library or another, and an event changes address. ([Which ones, and where](../4_qb_core/messaging.md#payloads-must-be-trivially-relocatable-not-merely-copyable).)
- **A by-value `std::string` is NOT valid in an event, on any path.** The runtime relocates events with raw `memcpy`: the bytes are copied to a new address and the source is abandoned without a destructor running there, so a member holding a pointer into its own storage dangles after the move. This is not a cross-core-only concern: the source pipe `memcpy`s everything it already holds when it grows, and `reply`/`forward` byte-recycle the event — both apply to a same-core `push`. A *short* `std::string` is exactly the offending shape on libstdc++ (small-string buffer referenced by an internal pointer): the receiver reads reused memory and its destructor frees a non-heap address. libc++ recomputes `data()` from `this`, so this corrupts on Linux while passing every macOS test. Use `qb::string<N>`, or box the string in a `std::shared_ptr`. ([Full rule, and what the debug-build check does and does not cover](../4_qb_core/messaging.md#payloads-must-be-trivially-relocatable-not-merely-copyable).)
- **Large or shared payloads:** wrap them in a `std::shared_ptr` so that crossing cores copies only the pointer, not the bytes.

### System and quality-of-service variants

`qb/core/Event.h` also defines events the runtime itself uses, and which your handlers may opt into:

- `qb::KillEvent` — requests an actor to terminate. The default `qb::Actor::on(const KillEvent&)` calls `kill()`.
- `qb::SignalEvent` — delivers an OS signal number to an actor.
- `qb::PingEvent` / `qb::RequireEvent` — drive actor discovery via `require<T>()`; see [the actor model](./actor_model.md).
- `qb::EventQOS0` — a distinct base whose constructor sets QoS to `0`, the lowest priority; `EventQOS2` and `EventQOS1` are aliases of `Event` itself (priority is held in the header).
- `qb::ServiceEvent` — a base for service-to-service messages that can be bounced back to a forwarding address through its `received()` helper.

## Sending events

All five send primitives are members of `qb::Actor`, so you call them from inside a handler or lifecycle method. Each constructs the event in the destination's pipe; you never allocate it yourself.

### `push` — ordered delivery (the default)

```cpp
template <typename _Event, typename... _Args>
_Event &push(ActorId const &dest, _Args &&...args) const noexcept;
```

`push<E>(dest, args...)` constructs an `E` in the pipe from this actor (the source) to `dest` and returns a **mutable reference** to it. Set any additional fields on that reference before your handler returns. Use `push` unless you have a specific reason not to.

> **The returned reference lives until the handler or callback that obtained it returns** — not one instruction longer, and whatever is pushed in between. The pipe is segmented: a later `push`/`send`/`broadcast` resolving to that core links a new segment when it needs room and never reallocates or compacts what an earlier push placed. The engine consumes the event only between handlers, and that is when the reference dies — so a coroutine handler must be done with it **before its first `co_await`**, and it must never be stored in a member. (Until 3.2 the pipe was contiguous and the reference died at the very next event queued to that core; code written to that rule is still correct.) Pinned by `SegmentedPipeContract.*` in `qb/tests/io/unit/core/segmented-pipe.cpp` and `PushReferenceStability.*` in `qb/tests/core/system/messaging/push-reference-stability.cpp`.
<!-- src: qb/src/qb/core/Actor.h:1113-1125; qb/src/qb/core/Pipe.h:128-138 -->

```cpp
// src: derived from qb/src/qb/core/Actor.h (push, mutable-reference idiom)
auto &evt = push<UpdateValue>(target_id, /*key=*/7, /*value=*/0.0);
evt.value = 42.5;              // OK — nothing queued in between

push<Other>(target_id);        // `evt` is dead from here on
// evt.value = 1.0;            // UB: may write into `Other`, silently
```

**Ordering guarantee.** Events sent with `push` from one source actor to one destination actor are delivered in the order they were pushed (FIFO per source→destination pipe). This is a *pairwise* guarantee: it says nothing about the relative order of events arriving at one actor from *different* sources, nor about events sent to *different* destinations.

The fluent form `to(dest)` returns an `EventBuilder` that chains pushes over the same pipe, preserving that order:

```cpp
// src: qb/src/qb/core/Actor.h (EventBuilder)
to(target_id)
    .push<StartProcessing>()
    .push<UpdateValue>(7, 42.5)
    .push<LogLine>("done");
```

### `send` — unordered, for trivially destructible events

```cpp
template <typename _Event, typename... _Args>
void send(ActorId const &dest, _Args &&...args) const noexcept;
```

`send<E>(dest, args...)` is a fire-and-forget variant. It returns nothing and makes **no ordering guarantee** (even between two sends from the same source to the same destination). `E` **should be trivially destructible**, and *must* be when it derives from `qb::EventQOS0` — the one class of event the engine is allowed to **drop** when a peer's mailbox is full, discarding it without running its destructor, which is where a heap-backed member would leak. That case is a compile error at every enqueue sink; for a plain `qb::Event` subclass the framework disposes the payload exactly once on every delivery path, so a `std::vector` member is legitimate though still worth avoiding in a fire-and-forget message. Use `qb::string<N>` or plain data members where you can. Prefer `push` unless ordering genuinely does not matter for the message.

The trivially-destructible requirement is a usage contract documented on `Actor::send` (`qb/src/qb/core/Actor.h`). It is enforced at compile time only for events that derive from `qb::EventQOS0`, through a `static_assert` in `qb::detail::routing_safe_type_id` (`qb/src/qb/core/Event.h`) — the one function every enqueue sink calls, so all four spellings are covered. A plain `qb::Event` subclass with a non-trivial member still compiles, and is disposed correctly on every delivery path; the constraint that remains yours to honor is trivial *relocatability*.

### `broadcast` — every actor on every core

```cpp
template <typename _Event, typename... _Args>
void broadcast(_Args &&...args) const noexcept;
```

`broadcast<E>(args...)` delivers a copy of the event to every actor currently running across all `VirtualCore`s, with this actor as the source. It is built on the `send` path (`qb::VirtualCore::broadcast` calls `send` once per core), so it carries the same trivially-destructible expectation: broadcast plain-data or `qb::string<N>` events, not events holding `std::string`/`std::vector`. To target every actor on a single core instead, push to a `qb::BroadcastId`:

```cpp
// src: qb/tests/core/system/messaging/messaging-api.cpp:247; qb/src/qb/core/ActorId.h:554 (BroadcastId)
broadcast<SystemNotice>("shutting down");         // all actors, all cores
push<SystemNotice>(qb::BroadcastId(core_id), ""); // all actors on one core
```

### `reply` and `forward` — reuse a received event

```cpp
void reply(Event &event) const noexcept;
void forward(ActorId dest, Event &event) const noexcept;
```

These two recycle the event object you are currently handling instead of constructing a new one, so the handler must take its argument **by non-const reference**.

- `reply(event)` swaps the event's destination and source and re-marks it alive, returning it to whoever sent it (`qb/src/qb/core/VirtualCore.cpp`).
- `forward(dest, event)` sets the destination to `dest`, **preserves the original source**, and re-marks the event alive, so the new recipient still sees the original sender (`qb/src/qb/core/Actor.cpp`).

```cpp
// src: qb/tests/core/system/messaging/messaging-reply-forward.cpp (reply/forward handlers)
void on(WorkItem &event) {       // non-const reference is required
    event.result = compute(event.input);
    reply(event);                // back to event.getSource()
}

void on(WorkForward &event) {    // non-const reference is required
    forward(_worker_id, event);  // re-route; original source preserved
}
```

Three constraints follow from the implementation:

1. **Broadcast events cannot be replied to or forwarded.** If `event.getDestination()` is a broadcast id, `reply`/`forward` log a warning and drop the call (`qb/src/qb/core/Actor.cpp`).
2. **Both route through the unordered `send` path,** not `push`. A replied or forwarded event therefore carries no ordering guarantee relative to events you `push` to the same destination — cross-core it arrives *before* them. `push_reply(event)` and `push_forward(dest, event)` are the same answers through `push`: FIFO with everything you pushed to that destination, delivered at the end of the pass.
3. **Both byte-copy the existing event** (`qb::VirtualCore::send(Event const&)` relocates it with `qb::detail::event_wire::copy` into a pipe, or raw into the peer core's mailbox — on the same core as much as across cores), so they carry the same trivially-destructible expectation as `send`, and the relocation rule applies to them unconditionally. Reply or forward events whose members are plain data or `qb::string<N>`; copy a heap-backed payload out and `push` a fresh event instead.

### How the five primitives compare

| Primitive | Ordering | Event constraints | Destination | Returns |
| --- | --- | --- | --- | --- |
| `push<E>(dest, …)` | FIFO per source→dest | any `qb::Event` subclass | one actor | `E&` (valid until the handler returns) |
| `to(dest).push<E>(…)` | FIFO per source→dest | any `qb::Event` subclass | one actor | `EventBuilder&` |
| `send<E>(dest, …)` | none | trivially destructible | one actor | `void` |
| `broadcast<E>(…)` | none | trivially destructible (uses `send` path) | all actors, all cores | `void` |
| `reply(event)` / `forward(dest, event)` | none (uses `send` path) | non-broadcast received event; trivially destructible | source / `dest` | `void` |
| `push_reply(event)` / `push_forward(dest, event)` | FIFO with this actor's pushes to the destination (uses `push` path) | non-broadcast received event | source / `dest` | `void` |

The "trivially destructible" rows are a usage contract, not a statement about delivery: an event that *is* delivered has its destructor run exactly once by the receiving core, whichever primitive queued it. What the contract protects is the **drop** path — a `qb::EventQOS0` event discarded on a full peer mailbox is never disposed, and a heap-owning member then leaks. It is compiler-enforced only for events deriving from `qb::EventQOS0`; for a plain `qb::Event` subclass the requirement is yours to honor. Reach for `push` for heap-backed payloads such as a `std::vector`. Independently of all this, a by-value `std::string` is invalid in *any* event on *any* path — see the relocation rule under [Defining your own events](#defining-your-own-events).

## Receiving events

An actor handles an event in two steps: subscribe to the type, then implement a matching `on()` handler.

### Subscribe in `onInit()`

```cpp
template <event_type _Event, actor_type _Actor>
void registerEvent(_Actor &actor) const noexcept;
```

Call `registerEvent<E>(*this)` once per event type the actor handles, typically inside `onInit()` (invoked once after construction and ID assignment). Until an actor registers for a type, events of that type are not dispatched to it. Use `unregisterEvent<E>(*this)` to stop receiving a type at runtime.

### Implement an `on()` handler per type

For each registered type, provide a public `on()` method. The runtime selects the handler by the event's type id and the destination's `ActorId`. Choose the parameter form by intent:

- `void on(const E &event)` — read-only access to the event.
- `void on(E &event)` — non-const access, required when the handler will `reply(event)` or `forward(dest, event)`, or otherwise mutate the event in place.

```cpp
// src: derived from examples/01-actors/02-messaging.cpp
#include <qb/core/Actor.h>
#include <qb/io.h>

class DataHandler : public qb::Actor {
public:
    qb::io::async::task<bool> onInit() final {
        registerEvent<UpdateValue>(*this);
        registerEvent<UserCommand>(*this);
        registerEvent<qb::KillEvent>(*this);
        co_return true;
    }

    void on(const UpdateValue &event) { // read-only
        qb::io::cout() << "UpdateValue key=" << event.key
                       << " value=" << event.value
                       << " from " << event.getSource() << '\n';
    }

    void on(const UserCommand &event) { // read-only: heap-backed event
        // UserCommand boxes its text in a std::shared_ptr, so it is not trivially
        // destructible and carries the same expectation as send(): reply/forward
        // byte-recycle the event into the pipe. Read it (*event.input), then push a
        // fresh, trivially destructible response back to the sender.
        push<LogLine>(event.getSource(), "ack");
    }

    void on(const qb::KillEvent &) { kill(); }
};
```

### Sequential processing and event lifetime

A single actor processes its events one at a time, on its owning `VirtualCore` thread; one `on()` call completes before the next begins for that actor. Two rules follow from how the runtime treats the event object:

- **Do not retain a `push` return reference past the handler that obtained it.** It lives until that handler returns — across further pushes, but not across a `co_await` and not in a member. See [`push`](#push--ordered-delivery-the-default).
- **Treat an event as consumed after `reply`/`forward`.** Both recycle the same object into the outbound path, so the in-handler reference must not be read or modified afterward. If you need to keep data, copy it out before the call.

Conceptual flow from sender to handler:

```mermaid
sequenceDiagram
    participant A as Sender actor
    participant P as Source VirtualCore<br/>(outbound pipe)
    participant M as Receiver VirtualCore<br/>(lock-free MPSC mailbox)
    participant B as Receiver actor
    A->>P: push / send / broadcast / reply / forward
    Note over P: buffered, then flushed at the<br/>end of the core's loop iteration
    P->>M: cross-core: MPSC enqueue<br/>(same core: direct hand-off)
    M->>B: dequeue · dispatch by type id + destination id
    Note over B: on(const E&) runs to completion<br/>before B's next event begins
```

## Pitfalls

- **Using `send` with a non-trivially-destructible event.** Delivery itself is safe: the receiving core destroys the event exactly once, on every placement path. The contract exists for the **drop** path — a `qb::EventQOS0` event discarded on a full peer mailbox is never disposed, so a `std::vector` or smart-pointer member leaks there. For a plain `qb::Event` subclass this is a documented contract, not a compile error, so the mistake is silent — use `push` for those events.
- **Relying on cross-source ordering.** `push` orders events only per source→destination pipe. Events from two different senders to one actor have no defined relative order; do not assume one.
- **Assuming `reply`/`forward` preserve order with `push`.** They route through the unordered `send` path. If a response must follow earlier pushed events in order, use `push_reply` / `push_forward` — the same answers through `push`.
- **Replying to or forwarding a broadcast event.** The call is logged and dropped. Construct and send a fresh event to a concrete destination instead.
- **Forgetting `registerEvent`.** An actor receives only the types it has registered for; an unregistered event type is never dispatched to that actor.
- **Taking the event by `const&` and then calling `reply`/`forward`.** Both require a non-const reference. Declare the handler `void on(E &event)`.
- **`noexcept` send under allocation failure.** `push`, `send`, and `broadcast` are `noexcept`. Growing the pipe buffer or constructing the event under out-of-memory cannot report an error and calls `std::terminate()` (see `qb::Pipe::push`). Keep events small and allocation-light.

## See also

- [The actor model](./actor_model.md) — actors, `ActorId`, lifecycle, and discovery via `require<T>()`.
- [Concurrency model](./concurrency.md) — how `VirtualCore` threads schedule and isolate actors.
- [Asynchronous I/O model](./async_io.md) — the I/O runtime that backs the actor engine.
- [qb-core: event messaging](../4_qb_core/messaging.md) — pipes, `getPipe`, and `allocated_push` for large payloads.
- [qb-core: the actor](../4_qb_core/actor.md) — the full `qb::Actor` API.
